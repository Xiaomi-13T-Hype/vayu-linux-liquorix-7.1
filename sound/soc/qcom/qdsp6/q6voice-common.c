// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2020, Stephan Gerhold

#include <linux/module.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/soc/qcom/apr.h>
#include "q6voice-common.h"

#define APRV2_IBASIC_CMD_DESTROY_SESSION	0x0001003C
#define VSS_IVERSION_CMD_GET			0x00011378
#define VSS_IVERSION_RSP_GET			0x00011379

#define TIMEOUT_MS	300

struct q6voice_service {
	struct apr_device *adev;
	enum q6voice_service_type type;

	/* Protect sessions array */
	spinlock_t lock;
	struct q6voice_session *sessions[Q6VOICE_PATH_COUNT];

	wait_queue_head_t ver_wait;
	bool ver_done;
	bool ver_queried;
	char cvd_version[32];
};

/* Protect q6voice_services */
static DEFINE_SPINLOCK(q6voice_services_lock);
static struct q6voice_service *q6voice_services[Q6VOICE_SERVICE_COUNT] = {0};

int q6voice_common_probe(struct apr_device *adev, enum q6voice_service_type type)
{
	struct device *dev = &adev->dev;
	struct q6voice_service *svc, *current_svc;
	unsigned long flags;

	if (type >= Q6VOICE_SERVICE_COUNT)
		return -EINVAL;

	svc = devm_kzalloc(dev, sizeof(*svc), GFP_KERNEL);
	if (!svc)
		return -ENOMEM;

	svc->adev = adev;
	svc->type = type;
	spin_lock_init(&svc->lock);
	init_waitqueue_head(&svc->ver_wait);

	dev_set_drvdata(dev, svc);

	spin_lock_irqsave(&q6voice_services_lock, flags);
	current_svc = q6voice_services[type];
	if (!current_svc)
		q6voice_services[type] = svc;
	spin_unlock_irqrestore(&q6voice_services_lock, flags);

	return current_svc ? -EEXIST : 0;
}
EXPORT_SYMBOL_GPL(q6voice_common_probe);

void q6voice_common_remove(struct apr_device *adev)
{
	struct q6voice_service *svc = dev_get_drvdata(&adev->dev);
	enum q6voice_service_type type = svc->type;
	unsigned long flags;

	spin_lock_irqsave(&q6voice_services_lock, flags);
	if (q6voice_services[type] == svc)
		q6voice_services[type] = NULL;
	spin_unlock_irqrestore(&q6voice_services_lock, flags);

	/* TODO: Should probably free up sessions here??? */
}
EXPORT_SYMBOL_GPL(q6voice_common_remove);

static void q6voice_session_free(struct kref *ref)
{
	struct q6voice_session *s = container_of(ref, struct q6voice_session,
						 refcount);

	kfree(s);
}

static int q6voice_session_destroy(struct q6voice_session *s)
{
	struct apr_pkt cmd = {};

	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.opcode = APRV2_IBASIC_CMD_DESTROY_SESSION;

	return q6voice_common_send(s, &cmd.hdr);
}

void q6voice_session_release(struct q6voice_session *s)
{
	struct q6voice_service *svc = s->svc;
	unsigned long flags;

	if (s->handle)
		q6voice_session_destroy(s);

	spin_lock_irqsave(&svc->lock, flags);
	if (svc->sessions[s->port] == s)
		svc->sessions[s->port] = NULL;
	spin_unlock_irqrestore(&svc->lock, flags);

	kref_put(&s->refcount, q6voice_session_free);
}
EXPORT_SYMBOL_GPL(q6voice_session_release);

int q6voice_common_query_cvd_version(enum q6voice_service_type type)
{
	struct q6voice_service *svc;
	struct apr_pkt cmd = {};
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&q6voice_services_lock, flags);
	svc = q6voice_services[type];
	spin_unlock_irqrestore(&q6voice_services_lock, flags);
	if (!svc)
		return -ENODEV;

	if (svc->ver_queried)
		return 0;

	svc->ver_done = false;
	cmd.hdr.hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
					  APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.src_port = 0;
	cmd.hdr.dest_port = 0;
	cmd.hdr.token = 0;
	cmd.hdr.opcode = VSS_IVERSION_CMD_GET;

	ret = apr_send_pkt(svc->adev, &cmd);
	if (ret < 0)
		return ret;

	ret = wait_event_timeout(svc->ver_wait, svc->ver_done,
				 msecs_to_jiffies(TIMEOUT_MS));
	svc->ver_queried = true;
	if (!ret) {
		dev_warn(&svc->adev->dev, "CVD version query timed out\n");
		return -ETIMEDOUT;
	}

	dev_info(&svc->adev->dev, "CVD version: '%s'\n", svc->cvd_version);
	return 0;
}
EXPORT_SYMBOL_GPL(q6voice_common_query_cvd_version);

struct q6voice_session *
q6voice_session_create(enum q6voice_service_type type,
		       enum q6voice_path_type path, struct apr_hdr *hdr)
{
	struct q6voice_service *svc;
	struct q6voice_session *s;
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&q6voice_services_lock, flags);
	svc = q6voice_services[type];
	spin_unlock_irqrestore(&q6voice_services_lock, flags);
	if (!svc)
		return ERR_PTR(-ENODEV);

	s = kzalloc(sizeof(*s), GFP_KERNEL);
	if (!s)
		return ERR_PTR(-ENOMEM);

	s->dev = &svc->adev->dev;
	s->svc = svc;
	s->port = path;

	kref_init(&s->refcount);
	spin_lock_init(&s->lock);
	init_waitqueue_head(&s->wait);

	spin_lock_irqsave(&svc->lock, flags);
	if (svc->sessions[path]) {
		spin_unlock_irqrestore(&svc->lock, flags);
		kfree(s);
		return ERR_PTR(-EBUSY);
	}
	svc->sessions[path] = s;
	spin_unlock_irqrestore(&svc->lock, flags);

	dev_dbg(s->dev, "create session\n");

	ret = q6voice_common_send(s, hdr);
	if (ret)
		goto err;

	if (!s->handle) {
		dev_warn(s->dev, "failed to receive handle\n");
		ret = -EIO;
		goto err;
	}

	dev_dbg(s->dev, "handle: %d\n", s->handle);

	return s;

err:
	q6voice_session_release(s);
	return ERR_PTR(ret);
}
EXPORT_SYMBOL_GPL(q6voice_session_create);

static void q6voice_session_callback(struct q6voice_session *s,
				     const struct apr_resp_pkt *data)
{
	struct aprv2_ibasic_rsp_result_t *result = data->payload;
	unsigned long flags;

	if (data->hdr.opcode != APR_BASIC_RSP_RESULT) {
		dev_info(s->dev, "event/rsp: opcode %#x src_port %#x dest_port %#x len %d\n",
			 data->hdr.opcode, data->hdr.src_port,
			 data->hdr.dest_port, data->payload_size);
		if (data->payload && data->payload_size > 0)
			print_hex_dump(KERN_INFO, "q6voice-evt: ", DUMP_PREFIX_NONE,
				       16, 1, data->payload,
				       min_t(int, data->payload_size, 32), true);
		return;
	}

	dev_info(s->dev, "basic result: opcode %#x src_port %#x status %#x\n",
		 result->opcode, data->hdr.src_port, result->status);

	spin_lock_irqsave(&s->lock, flags);
	if (result->opcode != s->expected_opcode) {
		spin_unlock_irqrestore(&s->lock, flags);
		dev_warn(s->dev, "unexpected reply for opcode %#x (status: %#x)\n",
			 result->opcode, result->status);
		return;
	}

	if (!s->handle) {
		s->handle = data->hdr.src_port;
	} else if (s->handle != data->hdr.src_port) {
		spin_unlock_irqrestore(&s->lock, flags);
		dev_warn(s->dev, "unexpected reply for session %#x (!= %#x)\n",
			 data->hdr.src_port, s->handle);
		return;
	}

	s->result = result->status;
	s->expected_opcode = 0;
	spin_unlock_irqrestore(&s->lock, flags);

	wake_up(&s->wait);
}

int q6voice_common_callback(struct apr_device *adev, const struct apr_resp_pkt *data)
{
	struct device *dev = &adev->dev;
	struct q6voice_service *v = dev_get_drvdata(dev);
	struct q6voice_session *s;
	unsigned long flags;

	if (data->hdr.opcode == VSS_IVERSION_RSP_GET) {
		size_t n = 0;

		if (data->payload && data->payload_size > 0) {
			n = min_t(size_t, data->payload_size, sizeof(v->cvd_version) - 1);
			memcpy(v->cvd_version, data->payload, n);
		}
		v->cvd_version[n] = '\0';
		v->ver_done = true;
		wake_up(&v->ver_wait);
		return 0;
	}

	dev_dbg(dev, "callback: %#x\n", data->hdr.opcode);

	if (data->hdr.dest_port >= Q6VOICE_PATH_COUNT) {
		dev_warn(dev, "callback() called for unhandled/invalid path: %d opcode %#x\n",
			 data->hdr.dest_port, data->hdr.opcode);
		return 0;
	}

	spin_lock_irqsave(&v->lock, flags);
	s = v->sessions[data->hdr.dest_port];
	if (s)
		kref_get(&s->refcount);
	spin_unlock_irqrestore(&v->lock, flags);

	if (s) {
		q6voice_session_callback(s, data);
		kref_put(&s->refcount, q6voice_session_free);
	} else {
		dev_info(dev, "inactive path %d callback: opcode %#x src_port %#x len %d\n",
			 data->hdr.dest_port, data->hdr.opcode,
			 data->hdr.src_port, data->payload_size);
	}

	return 0;
}
EXPORT_SYMBOL_GPL(q6voice_common_callback);

int q6voice_common_send(struct q6voice_session *s, struct apr_hdr *hdr)
{
	unsigned long flags;
	int ret;

	hdr->hdr_field = APR_HDR_FIELD(APR_MSG_TYPE_SEQ_CMD,
				       APR_HDR_LEN(APR_HDR_SIZE), APR_PKT_VER);
	hdr->src_port = s->port;
	hdr->dest_port = s->handle;
	hdr->token = 0;

	spin_lock_irqsave(&s->lock, flags);
	s->expected_opcode = hdr->opcode;
	s->result = 0;
	spin_unlock_irqrestore(&s->lock, flags);

	ret = apr_send_pkt(s->svc->adev, (struct apr_pkt *)hdr);
	if (ret < 0)
		return ret;

	ret = wait_event_timeout(s->wait, (s->expected_opcode == 0),
				 msecs_to_jiffies(TIMEOUT_MS));
	if (!ret) {
		s->expected_opcode = 0;
		return -ETIMEDOUT;
	}

	if (s->result > 0) {
		dev_err(s->dev, "command %#x failed with error %d\n",
			hdr->opcode, s->result);
		return -EIO;
	}

	return 0;
}
EXPORT_SYMBOL_GPL(q6voice_common_send);

MODULE_AUTHOR("Stephan Gerhold <stephan@gerhold.net>");
MODULE_DESCRIPTION("Q6Voice common session management");
MODULE_LICENSE("GPL v2");
