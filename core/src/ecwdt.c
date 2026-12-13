/* EC 的开机看门狗（固件叫它 POST 看门狗，EC 命令 0x55）：请求帧、回包校验与重试。I2C 传输由第二级
 * efi/lib/gk3ecwdt.c 经 gk3_ec_io 交进来。
 *
 * 照固件 HwEcLib（BIOS 2.16，HwOpenWdtDxe 的 HwPostWdt 与 HWEC_Interface_Qcom）：
 *   请求  02 55 03 op hi lo          op 3 停止、1 武装 (hi,lo) 秒、4 读超时次数
 *   回包  err len data… PEC          err 为 0、len 不超过命令的回包长度（0x55 为 1）；
 *                                    PEC 为 CRC-8（多项式 0x07、初值 0），覆盖 70 请求帧 71 err len data…
 *                                    （70/71 是 EC 地址 0x38 的写/读地址字节）。没有回包数据的命令回 err PEC，
 *                                    固件的 HwEcDataCheck 另走一支（0x4284），这里不支持
 *   重试  失败最多试 3 次、间隔 20 ms（HwEcLib 0x2360）
 * 调查与依据见工作区 experiments/ec-boot-watchdog-20261213/REPORT.md。 */
#include "gk3core.h"

uint8_t gk3_ec_crc8(uint8_t crc, const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++)
            crc = (uint8_t)((crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1);
    }
    return crc;
}

void gk3_ec_wdt_frame(uint8_t op, uint16_t sec, uint8_t out[GK3_EC_WDT_FRAME])
{
    out[0] = 0x02;
    out[1] = GK3_EC_CMD_WDT;
    out[2] = 3;
    out[3] = op;
    out[4] = (uint8_t)(sec >> 8);
    out[5] = (uint8_t)sec;
}

gk3_err gk3_ec_check(const uint8_t *req, size_t req_len, const uint8_t *rsp, size_t rsp_len, uint8_t max_data)
{
    if (!req || !rsp || rsp_len < 3 || max_data == 0)
        return GK3_EINVAL;
    if (rsp[0] != 0)
        return GK3_EIO;
    uint8_t n = rsp[1];
    if (n > max_data || (size_t)n + 3 > rsp_len)
        return GK3_ERANGE;
    uint8_t addr_w = (uint8_t)(GK3_EC_ADDR << 1), addr_r = (uint8_t)((GK3_EC_ADDR << 1) | 1);
    uint8_t crc = gk3_ec_crc8(0, &addr_w, 1);
    crc = gk3_ec_crc8(crc, req, req_len);
    crc = gk3_ec_crc8(crc, &addr_r, 1);
    crc = gk3_ec_crc8(crc, rsp, (size_t)n + 2);
    return crc == rsp[n + 2] ? GK3_OK : GK3_ECRC;
}

gk3_err gk3_ec_wdt_send(const gk3_ec_io *io, uint8_t op, uint16_t sec, uint8_t rsp[GK3_EC_WDT_RSP], unsigned *tries)
{
    if (tries)
        *tries = 0;
    if (!io || !io->xfer || !rsp)
        return GK3_EINVAL;
    uint8_t req[GK3_EC_WDT_FRAME];
    gk3_ec_wdt_frame(op, sec, req);
    gk3_err e = GK3_EIO;
    for (unsigned t = 1; t <= GK3_EC_TRIES; t++) {
        if (t > 1 && io->sleep_ms)
            io->sleep_ms(io->ctx, GK3_EC_RETRY_MS);
        if (tries)
            *tries = t;
        for (unsigned i = 0; i < GK3_EC_WDT_RSP; i++)
            rsp[i] = 0;
        size_t done = 0;
        if (io->xfer(io->ctx, req, sizeof(req), rsp, GK3_EC_WDT_RSP, &done) != 0 ||
            done != sizeof(req) + GK3_EC_WDT_RSP)
            e = GK3_EIO;
        else
            e = gk3_ec_check(req, sizeof(req), rsp, GK3_EC_WDT_RSP, 1);
        if (e == GK3_OK)
            break;
    }
    return e;
}
