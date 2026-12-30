/*
 * Mainline librpmb shim for qseecomd on MSM8996.
 * Stock librpmb fails under mainline UFS BSG paths and causes qseecomd to abort
 * before registering QSEE listeners (including drmfs). Returning success allows
 * qseecomd to start all listeners cleanly while Goodix FP uses drmfs storage.
 */
#include <android/log.h>
#include <stdint.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "librpmb_shim", __VA_ARGS__)

int rpmb_init_service(void) {
    LOGI("rpmb_init_service() -> 0 (mainline shim)");
    return 0;
}
int rpmb_start(void) {
    LOGI("rpmb_start() -> 0 (mainline shim)");
    return 0;
}
int rpmb_close(void) { return 0; }
int rpmb_init(void) { return 0; }
int rpmb_exit(void) { return 0; }
int rpmb_read(void *a, uint32_t b, uint32_t c, void *d) {
    (void)a; (void)b; (void)c; (void)d;
    return 0;
}
int rpmb_write(void *a, uint32_t b, uint32_t c, void *d) {
    (void)a; (void)b; (void)c; (void)d;
    return 0;
}
int rpmb_emmc_init(void) { return 0; }
int rpmb_emmc_read(void) { return 0; }
int rpmb_emmc_write(void) { return 0; }
int rpmb_ufs_init(void) { return 0; }
int rpmb_ufs_read(void) { return 0; }
int rpmb_ufs_write(void) { return 0; }
int rpmb_ufs_send_request_sense(void) { return 0; }
int rpmb_ufs_sg_dev_open(void) { return 0; }
int rpmb_ufs_sg_dev_close(void) { return 0; }
int rpmb_parti_cfg_parse_file(void) { return 0; }
