// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2012-2017, The Linux Foundation. All rights reserved.
// Copyright (c) 2020, Stephan Gerhold

#include <linux/module.h>
#include <linux/of.h>
#include <linux/soc/qcom/apr.h>
#include "q6cvp.h"
#include "q6dsp-common.h"
#include "q6voice-common.h"

#define VSS_IVOCPROC_DIRECTION_RX	0
#define VSS_IVOCPROC_DIRECTION_TX	1
#define VSS_IVOCPROC_DIRECTION_RX_TX	2

#define VSS_IVOCPROC_PORT_ID_NONE	0xFFFF

#define VSS_IVOCPROC_TOPOLOGY_ID_NONE			0x00010F70
#define VSS_IVOCPROC_TOPOLOGY_ID_TX_SM_ECNS_V2		0x00010F89
#define VSS_IVOCPROC_TOPOLOGY_ID_RX_DEFAULT		0x00010F77

#define VSS_IVOCPROC_VOCPROC_MODE_EC_INT_MIXING		0x00010F7C
#define VSS_ICOMMON_CAL_NETWORK_ID_NONE			0x0001135E

#define VSS_IVOCPROC_CMD_ENABLE				0x000100C6
#define VSS_IVOCPROC_CMD_DISABLE			0x000110E1
#define VSS_IVOCPROC_CMD_TOPOLOGY_COMMIT		0x00013198
#define VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V2	0x000112BF
#define VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V3	0x00013169

#define VSS_ICOMMON_CMD_SET_PARAM_V2			0x0001133D
#define VSS_ICOMMON_CMD_SET_PARAM_V3			0x00013245
#define VSS_MODULE_CVD_GENERIC				0x0001316E
#define VSS_PARAM_TX_PORT_ENDPOINT_MEDIA_INFO		0x00013253
#define VSS_PARAM_RX_PORT_ENDPOINT_MEDIA_INFO		0x00013254
#define VSS_PARAM_VOCPROC_TX_CHANNEL_INFO		0x0001328E
#define VSS_PARAM_VOCPROC_RX_CHANNEL_INFO		0x0001328F
#define VSS_PARAM_VOCPROC_EC_REF_CHANNEL_INFO		0x00013290
#define VSS_NUM_CHANNELS_MAX				32

static bool cvp_v3 = true;
module_param(cvp_v3, bool, 0644);
MODULE_PARM_DESC(cvp_v3, "Use CREATE_FULL_CONTROL_SESSION_V3 (CVD >= 2.2)");

static unsigned int tx_topo = VSS_IVOCPROC_TOPOLOGY_ID_TX_SM_ECNS_V2;
module_param(tx_topo, uint, 0644);
MODULE_PARM_DESC(tx_topo, "CVP TX topology ID");

static unsigned int rx_topo = VSS_IVOCPROC_TOPOLOGY_ID_RX_DEFAULT;
module_param(rx_topo, uint, 0644);
MODULE_PARM_DESC(rx_topo, "CVP RX topology ID");

static bool send_fmt = true;
module_param(send_fmt, bool, 0644);
MODULE_PARM_DESC(send_fmt, "Send channel info, endpoint media info, and topology commit");

struct vss_ivocproc_cmd_create_full_control_session_v2_cmd {
	struct apr_hdr hdr;
	u16 direction;
	u16 tx_port_id;
	u32 tx_topology_id;
	u16 rx_port_id;
	u32 rx_topology_id;
	u32 profile_id;
	u32 vocproc_mode;
	u16 ec_ref_port_id;
	char name[20];
} __packed;

struct vss_param_vocproc_dev_channel_info {
	u32 num_channels;
	u32 bits_per_sample;
	u8 channel_mapping[VSS_NUM_CHANNELS_MAX];
} __packed;

struct vss_icommon_cmd_set_ch_info_v2 {
	struct apr_hdr hdr;
	u32 mem_handle;
	u64 mem_address;
	u32 mem_size;
	u32 module_id;
	u32 param_id;
	u16 param_size;
	u16 reserved;
	struct vss_param_vocproc_dev_channel_info channel_info;
} __packed;

struct vss_param_endpoint_media_format_info {
	u32 port_id;
	u16 num_channels;
	u16 bits_per_sample;
	u32 sample_rate;
	u8 channel_mapping[VSS_NUM_CHANNELS_MAX];
} __packed;

struct vss_icommon_cmd_set_media_info_v3 {
	struct apr_hdr hdr;
	u32 mem_handle;
	u64 mem_address;
	u32 mem_size;
	u32 module_id;
	u16 instance_id;
	u16 reserved1;
	u32 param_id;
	u32 param_size;
	struct vss_param_endpoint_media_format_info media_info;
} __packed;

static int q6cvp_send_channel_info(struct q6voice_session *cvp, u32 param_id)
{
	struct vss_icommon_cmd_set_ch_info_v2 cmd = {};

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_ICOMMON_CMD_SET_PARAM_V2;
	cmd.mem_size = sizeof(cmd) - offsetof(struct vss_icommon_cmd_set_ch_info_v2, module_id);
	cmd.module_id = VSS_MODULE_CVD_GENERIC;
	cmd.param_id = param_id;
	cmd.param_size = sizeof(cmd.channel_info);
	cmd.channel_info.num_channels = 2;
	cmd.channel_info.bits_per_sample = 16;
	cmd.channel_info.channel_mapping[0] = PCM_CHANNEL_FL;
	cmd.channel_info.channel_mapping[1] = PCM_CHANNEL_FR;

	return q6voice_common_send(cvp, &cmd.hdr);
}

static int q6cvp_send_endpoint_media_info(struct q6voice_session *cvp,
					  u32 param_id, u16 port_id)
{
	struct vss_icommon_cmd_set_media_info_v3 cmd = {};

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = VSS_ICOMMON_CMD_SET_PARAM_V3;
	cmd.mem_size = sizeof(cmd) - offsetof(struct vss_icommon_cmd_set_media_info_v3, module_id);
	cmd.module_id = VSS_MODULE_CVD_GENERIC;
	cmd.instance_id = 0;
	cmd.param_id = param_id;
	cmd.param_size = sizeof(cmd.media_info);
	cmd.media_info.port_id = port_id;
	cmd.media_info.num_channels = 2;
	cmd.media_info.bits_per_sample = 16;
	cmd.media_info.sample_rate = 48000;
	cmd.media_info.channel_mapping[0] = PCM_CHANNEL_FL;
	cmd.media_info.channel_mapping[1] = PCM_CHANNEL_FR;

	return q6voice_common_send(cvp, &cmd.hdr);
}

static int q6cvp_topology_commit(struct q6voice_session *cvp)
{
	struct apr_pkt cmd = {};

	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.opcode = VSS_IVOCPROC_CMD_TOPOLOGY_COMMIT;

	return q6voice_common_send(cvp, &cmd.hdr);
}

struct q6voice_session *q6cvp_session_create(enum q6voice_path_type path,
					     u16 tx_port, u16 rx_port)
{
	struct vss_ivocproc_cmd_create_full_control_session_v2_cmd cmd = {};

	cmd.hdr.pkt_size = sizeof(cmd);
	cmd.hdr.opcode = cvp_v3 ?
		VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V3 :
		VSS_IVOCPROC_CMD_CREATE_FULL_CONTROL_SESSION_V2;

	cmd.tx_topology_id = tx_topo;
	cmd.rx_topology_id = rx_topo;

	cmd.direction = VSS_IVOCPROC_DIRECTION_RX_TX;
	cmd.tx_port_id = tx_port;
	cmd.rx_port_id = rx_port;
	cmd.profile_id = VSS_ICOMMON_CAL_NETWORK_ID_NONE;
	cmd.vocproc_mode = VSS_IVOCPROC_VOCPROC_MODE_EC_INT_MIXING;
	cmd.ec_ref_port_id = VSS_IVOCPROC_PORT_ID_NONE;

	pr_info("q6cvp: create opcode=%#x tx_port=%#x rx_port=%#x tx_topo=%#x rx_topo=%#x\n",
		cmd.hdr.opcode, tx_port, rx_port, tx_topo, rx_topo);

	return q6voice_session_create(Q6VOICE_SERVICE_CVP, path, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvp_session_create);

int q6cvp_configure(struct q6voice_session *cvp, u16 tx_port, u16 rx_port)
{
	int ret;

	if (!send_fmt)
		return 0;

	ret = q6cvp_send_channel_info(cvp, VSS_PARAM_VOCPROC_RX_CHANNEL_INFO);
	if (ret)
		dev_warn(cvp->dev, "RX channel info failed: %d\n", ret);

	ret = q6cvp_send_channel_info(cvp, VSS_PARAM_VOCPROC_TX_CHANNEL_INFO);
	if (ret)
		dev_warn(cvp->dev, "TX channel info failed: %d\n", ret);

	ret = q6cvp_send_channel_info(cvp, VSS_PARAM_VOCPROC_EC_REF_CHANNEL_INFO);
	if (ret)
		dev_warn(cvp->dev, "EC_REF channel info failed: %d\n", ret);

	ret = q6cvp_send_endpoint_media_info(cvp, VSS_PARAM_RX_PORT_ENDPOINT_MEDIA_INFO, rx_port);
	if (ret)
		dev_warn(cvp->dev, "RX endpoint media info failed: %d\n", ret);

	ret = q6cvp_send_endpoint_media_info(cvp, VSS_PARAM_TX_PORT_ENDPOINT_MEDIA_INFO, tx_port);
	if (ret)
		dev_warn(cvp->dev, "TX endpoint media info failed: %d\n", ret);

	ret = q6cvp_topology_commit(cvp);
	if (ret)
		dev_warn(cvp->dev, "topology commit failed: %d\n", ret);

	return 0;
}
EXPORT_SYMBOL_GPL(q6cvp_configure);

int q6cvp_enable(struct q6voice_session *cvp, bool state)
{
	struct apr_pkt cmd = {};

	cmd.hdr.pkt_size = APR_HDR_SIZE;
	cmd.hdr.opcode = state ? VSS_IVOCPROC_CMD_ENABLE : VSS_IVOCPROC_CMD_DISABLE;

	return q6voice_common_send(cvp, &cmd.hdr);
}
EXPORT_SYMBOL_GPL(q6cvp_enable);

static int q6cvp_probe(struct apr_device *adev)
{
	return q6voice_common_probe(adev, Q6VOICE_SERVICE_CVP);
}

static const struct of_device_id q6cvp_device_id[]  = {
	{ .compatible = "qcom,q6cvp" },
	{},
};
MODULE_DEVICE_TABLE(of, q6cvp_device_id);

static struct apr_driver qcom_q6cvp_driver = {
	.probe = q6cvp_probe,
	.remove = q6voice_common_remove,
	.callback = q6voice_common_callback,
	.driver = {
		.name = "qcom-q6cvp",
		.of_match_table = of_match_ptr(q6cvp_device_id),
	},
};

module_apr_driver(qcom_q6cvp_driver);

MODULE_AUTHOR("Stephan Gerhold <stephan@gerhold.net>");
MODULE_DESCRIPTION("Q6 Core Voice Processor");
MODULE_LICENSE("GPL v2");
