/* gk3ecwdt：停止 EC 的开机看门狗（见 gk3ecwdt.h）。 */
#include "gk3ecwdt.h"

static const EFI_GUID guid_qcom_i2c = {0xb27ae8b1, 0x3e10, 0x4d07, {0xab, 0x5c, 0xeb, 0x9a, 0x6d, 0xc6, 0xfa, 0x8f}};
/* 华为的触摸启动协议（efi/boot/menu.c 的 touch_open 也用它）：只有 gaokun3 的固件有，这里拿它判断机型，
 * 免得在别的高通机器上往 I2C 实例 16 的 0x38 写东西 */
static const EFI_GUID guid_hw_touch_init = {0x8d59d323, 0xc654, 0x4ae7, {0x7b, 0x15, 0xf2, 0x59, 0x04, 0x99, 0x2a, 0x42}};

#define QCOM_I2C_REVISION 0x10000ull
#define EC_I2C_INSTANCE 0x10u      /* "/dev/i2c16"，QUP 0xA9C000 */
#define I2C_FLAG_START 0x1u
#define I2C_FLAG_STOP 0x2u
#define I2C_FLAG_WRITE 0x4u
#define I2C_FLAG_READ 0x8u

/* 结构体与参数照 I2C.efi 的接口表（0x80a8）和 HwOpenWdtDxe 的调用（0x4514） */
typedef struct {
    UINT32 bus_khz, addr, addr_type, stretch_us, core_cfg[2];
} i2c_cfg;                     /* 24 字节 */
typedef struct {
    UINT8 *buf;
    UINT32 len, flags;
} i2c_desc;                    /* 16 字节 */
typedef struct qcom_i2c {
    UINT64 revision;
    EFI_STATUS (EFIAPI *open)(UINT32 instance, VOID **h);
    VOID *read, *write;
    EFI_STATUS (EFIAPI *transfer)(VOID *h, i2c_cfg *cfg, i2c_desc *desc, UINT32 count, VOID *cb, VOID *ctx,
                                  UINT32 delay_us, UINT32 *done);
    EFI_STATUS (EFIAPI *close)(VOID *h);
} qcom_i2c;

/* 一次传输：Open、写帧读回包、Close（固件在校验失败的路径上漏了 Close，这里每次都关）；重试与校验在 libgk3core 的
 * gk3_ec_wdt_send。最后一次的 EFI 状态记在 ctx 里供日志用 */
typedef struct {
    qcom_i2c *i2c;
    EFI_STATUS st;
} xfer_ctx;

static int xfer(void *c, uint8_t *req, size_t req_len, uint8_t *rsp, size_t rsp_len, size_t *done)
{
    xfer_ctx *x = c;
    VOID *h = NULL;
    *done = 0;
    x->st = x->i2c->open(EC_I2C_INSTANCE, &h);
    if (!EFI_ERROR(x->st) && !h)
        x->st = EFI_DEVICE_ERROR;
    if (EFI_ERROR(x->st))
        return -1;
    i2c_cfg cfg = {400, GK3_EC_ADDR, 0, 500, {0, 0}};
    i2c_desc d[2] = {
        {req, (UINT32)req_len, I2C_FLAG_START | I2C_FLAG_WRITE},
        {rsp, (UINT32)rsp_len, I2C_FLAG_START | I2C_FLAG_STOP | I2C_FLAG_READ},
    };
    UINT32 n = 0;
    x->st = x->i2c->transfer(h, &cfg, d, 2, NULL, NULL, 0, &n);
    x->i2c->close(h);
    *done = n;
    return EFI_ERROR(x->st) ? -1 : 0;
}

static void sleep_ms(void *c, unsigned ms)
{
    gk3_bs->Stall((UINTN)ms * 1000u);
}

EFI_STATUS gk3_ec_wdt_stop(void)
{
    static bool sent;
    static EFI_STATUS result;
    if (sent)
        return result;
    sent = true;
    VOID *hw = NULL;
    qcom_i2c *i2c = NULL;
    if (EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&guid_hw_touch_init, NULL, &hw)) || !hw) {
        gk3_logd("ecwdt: not a gaokun3 firmware, not sent\n");
        return result = EFI_UNSUPPORTED;
    }
    if (EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&guid_qcom_i2c, NULL, (void **)&i2c)) || !i2c) {
        gk3_logd("ecwdt: no Qualcomm I2C protocol, not sent\n");
        return result = EFI_NOT_FOUND;
    }
    if (i2c->revision != QCOM_I2C_REVISION) {
        gk3_logd("ecwdt: I2C protocol revision 0x%llx unknown, not sent\n", (unsigned long long)i2c->revision);
        return result = EFI_UNSUPPORTED;
    }
    xfer_ctx x = {i2c, EFI_SUCCESS};
    gk3_ec_io io = {xfer, sleep_ms, &x};
    uint8_t rsp[GK3_EC_WDT_RSP];
    unsigned tries = 0;
    gk3_err e = gk3_ec_wdt_send(&io, GK3_EC_WDT_STOP, 0, rsp, &tries);
    result = e == GK3_OK ? EFI_SUCCESS : EFI_ERROR(x.st) ? x.st : e == GK3_ECRC ? EFI_CRC_ERROR : EFI_DEVICE_ERROR;
    gk3_logd("ecwdt: stop %s (%s, try %u, efi %s, rsp %02x %02x %02x %02x)\n", e == GK3_OK ? "ok" : "failed",
             gk3_strerror(e), tries, gk3_efi_strerror(x.st), rsp[0], rsp[1], rsp[2], rsp[3]);
    return result;
}
