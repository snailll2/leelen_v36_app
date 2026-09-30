
/**
 * @file lv_port_indev_templ.h
 *
 */

 /*Copy this file as "lv_port_indev.h" and set this value to "1" to enable content*/
#if 1

#ifndef LV_PORT_INDEV_TEMPL_H
#define LV_PORT_INDEV_TEMPL_H

#ifdef __cplusplus
extern "C" {
#endif

/*********************
 *      INCLUDES
 *********************/
#include "lvgl/lvgl.h"

#include <stdio.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <linux/input.h>
#include <errno.h>
#include <time.h>

extern int touch_fd; //触摸屏对应设备文件的文件描述符

/*********************
 *      DEFINES
 *********************/

/**********************
 *      TYPEDEFS
 **********************/

/**********************
 * GLOBAL PROTOTYPES
 **********************/
void lv_port_indev_init(void);

/* 软件触摸注入(Web 远程控制):把一次按下/抬起/移动事件入队。
 * x/y = 屏幕物理像素(0..1023 / 0..599),down:1=按下 0=抬起。
 * 由 Web 线程调用,LVGL 主线程在 touchpad_read 中优先消费。
 * 队列满时丢弃并返回 -1,否则返回 0。 */
int ic_indev_inject(int x, int y, int down);

/**********************
 *      MACROS
 **********************/

#ifdef __cplusplus
} /*extern "C"*/
#endif

#endif /*LV_PORT_INDEV_TEMPL_H*/

#endif /*Disable/Enable content*/
