/*
 * ic_camera.h - 视频采集 + H264 编码 (vi -> venc)
 */
#ifndef _IC_CAMERA_H_
#define _IC_CAMERA_H_

#include "ic_common.h"

/* 启动采集/编码线程.
 * @cfg: sensor/isp 配置文件路径(如 isp_gc4653_*.conf),可传 NULL 用默认.
 * @w/@h/@fps: 目标分辨率与帧率.
 * return: 0 成功
 */
int ic_camera_start(const char *cfg, int w, int h, int fps);

/* 停止并释放 */
void ic_camera_stop(void);

/* 抓拍一张 JPEG: 走同一条编码链(或独立 MJPEG channel),
 * 存到 path (如 /usr/photo/monitor/xxx.jpeg)
 * return: 0 成功 */
int ic_camera_snap(const char *path);

#endif /* _IC_CAMERA_H_ */
