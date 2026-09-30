#ifndef IC_OTA_H
#define IC_OTA_H
/* ic_ota - 在线更新(见 ic_ota.c 头注释) */

#define IC_OTA_S_IDLE        0   /* 空闲 */
#define IC_OTA_S_CHECKING    1   /* 正在检查(version.json 多源拉取) */
#define IC_OTA_S_CHECK_OK    2   /* 检查完成,可 download */
#define IC_OTA_S_DOWNLOADING 3   /* 下载中(got/size 是进度) */
#define IC_OTA_S_READY       4   /* 下载+校验完成,可 apply */
#define IC_OTA_S_FLASHING    5   /* 刷写+重启中(自更新脚本已拉起) */
#define IC_OTA_S_FAIL        6   /* 失败(err 有原因) */

int  ic_ota_check_start(void);      /* 后台检查;已在跑返回 1 */
int  ic_ota_download_start(void);   /* 需先 check 成功;否则 -2 */
int  ic_ota_apply(void);            /* 自更新脚本;设备将重启 */
int  ic_ota_status(char * out, int cap);
void ic_ota_abort(void);
/* 浏览器中转上传(DNS 污染环境的 fallback,见 ic_ota.c 尾注释) */
int  ic_ota_begin(long size, const char * md5, const char * ver);
int  ic_ota_chunk(const unsigned char * data, int len);   /* 返回 1=收满可 finalize */
int  ic_ota_finalize(void);

#endif /* IC_OTA_H */
