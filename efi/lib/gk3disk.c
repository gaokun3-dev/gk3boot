/* gk3disk：自己 ESP 所在的整盘、主 GPT、分区内的字节读写（见 gk3disk.h）。
 * 从第二级的 step_disk 与 misc_write 抽出来，第一级用同一套规则。 */
#include "gk3disk.h"

const char *gk3_disk_open(gk3_disk *d, EFI_HANDLE esp_handle, bool writable)
{
    static char why[200];
    static char *dp;                   /* 设备路径的文字（只进日志）；不放 .bss，理由同 gk3efi.c 的 line_get */
    UINTN n = 0, matches = 0;
    EFI_HANDLE *hs = NULL;

    gk3_memset(d, 0, sizeof(*d));
    EFI_DEVICE_PATH_PROTOCOL *esp = gk3_dp_of(esp_handle);
    const EFI_DEVICE_PATH_PROTOCOL *hd = gk3_dp_find_hd(esp);
    if (!esp || !hd)
        return "own device path has no HD node";
    d->hd = hd;
    size_t prefix = (size_t)((const uint8_t *)hd - (const uint8_t *)esp);
    if (!dp)
        dp = gk3_alloc(1024);
    if (dp) {
        gk3_dp_text(esp, dp, 1024);
        gk3_logd("esp_dp: %s\n", dp);
    }

    EFI_STATUS st = gk3_handles(&gk3_guid_block_io, &n, &hs);
    if (EFI_ERROR(st)) {
        gk3_snprintf(why, sizeof(why), "LocateHandleBuffer(BlockIo): %s", gk3_efi_strerror(st));
        return why;
    }
    for (UINTN i = 0; i < n; i++) {
        EFI_BLOCK_IO_PROTOCOL *b = NULL;
        if (EFI_ERROR(gk3_bs->HandleProtocol(hs[i], (EFI_GUID *)&gk3_guid_block_io, (void **)&b)) || !b || !b->Media)
            continue;
        EFI_DEVICE_PATH_PROTOCOL *dpn = gk3_dp_of(hs[i]);
        /* 整盘 = 自己 ESP 的设备路径去掉 HD 节点（前缀 + 结束节点） */
        if (!b->Media->LogicalPartition && dpn && gk3_dp_size(dpn) == prefix + 4 && !gk3_memcmp(dpn, esp, prefix)) {
            matches++;
            if (!d->bio) {
                d->bio = b;
                if (dp) {
                    gk3_dp_text(dpn, dp, 1024);
                    gk3_logd("whole_disk: %s bs=%u last=%llu ro=%u\n", dp, b->Media->BlockSize,
                             (unsigned long long)b->Media->LastBlock, b->Media->ReadOnly);
                }
            }
        }
    }
    gk3_free(hs);
    /* 设计稿 §4.2 第 1 步：本盘找不到（或不唯一）时要扫所有整盘；这一版直接算失败 */
    if (matches != 1) {
        gk3_snprintf(why, sizeof(why), "whole-disk candidates for own ESP: %llu (expected 1)",
                     (unsigned long long)matches);
        return why;
    }
    if (d->bio->Media->BlockSize < 512 || d->bio->Media->BlockSize > 4096 || d->bio->Media->IoAlign > 4096) {
        gk3_snprintf(why, sizeof(why), "unsupported block size %u / io_align %u", d->bio->Media->BlockSize,
                     d->bio->Media->IoAlign);
        return why;
    }
    if (writable)
        gk3_blk_from_bio_rw(&d->dev, &d->ctx, d->bio);
    else
        gk3_blk_from_bio(&d->dev, &d->ctx, d->bio);

    uint32_t bs = d->dev.block_size;
    uint8_t *hdr = gk3_alloc_pages(bs);
    gk3_gpt g0;
    if (!hdr)
        return "alloc";
    if (d->dev.read(d->dev.ctx, 1, 1, hdr)) {
        gk3_free_pages(hdr, bs);
        gk3_snprintf(why, sizeof(why), "read LBA1: %s", gk3_efi_strerror(d->ctx.last_err));
        return why;
    }
    gk3_err e = gk3_gpt_parse_header(hdr, bs, &g0);
    if (e) {
        gk3_free_pages(hdr, bs);
        gk3_snprintf(why, sizeof(why), "GPT header: %s", gk3_strerror(e));
        return why;
    }
    size_t elen = ((size_t)g0.num_entries * g0.entry_size + bs - 1) / bs * bs;
    if (!(d->entries = gk3_alloc_pages(elen))) {
        gk3_free_pages(hdr, bs);
        gk3_snprintf(why, sizeof(why), "alloc entries %llu", (unsigned long long)elen);
        return why;
    }
    d->entries_len = elen;
    e = gk3_gpt_read(&d->dev, &d->gpt, hdr, d->entries, elen);
    gk3_free_pages(hdr, bs);
    if (e) {
        gk3_snprintf(why, sizeof(why), "GPT: %s (efi %s)", gk3_strerror(e), gk3_efi_strerror(d->ctx.last_err));
        return why;
    }
    return NULL;
}

const char *gk3_disk_check_esp(gk3_disk *d)
{
    static char why[80];
    const uint8_t *h = (const uint8_t *)d->hd;
    gk3_gpt_part ep;
    /* HD 节点：+4 分区号 u32、+24 签名（GUID）、+41 签名类型（2 = GPT） */
    if (!h || h[41] != 2 || gk3_gpt_get(&d->gpt, gk3_le32(h + 4) - 1, &ep) || gk3_memcmp(ep.part_guid, h + 24, 16)) {
        gk3_snprintf(why, sizeof(why), "own ESP (partition %u) not found in this GPT", h ? gk3_le32(h + 4) : 0);
        return why;
    }
    d->esp_index = ep.index;
    gk3_guid_str(ep.part_guid, d->esp_uuid);
    return NULL;
}

const char *gk3_disk_part_open(const gk3_disk *d, const char *name, gk3_part *p)
{
    static char why[80];
    gk3_memset(p, 0, sizeof(*p));
    gk3_err e = gk3_gpt_find(&d->gpt, name, &p->p);
    if (e) {
        gk3_snprintf(why, sizeof(why), "%s: %s", name, gk3_strerror(e));
        return why;
    }
    p->blocks = p->p.last_lba - p->p.first_lba + 1;
    if (!(p->scratch = gk3_alloc_pages(2 * d->dev.block_size)))
        return "alloc";
    return NULL;
}

gk3_err gk3_part_read(const gk3_disk *d, const gk3_part *p, uint64_t off, void *out, size_t len)
{
    return gk3_blk_read_bytes(&d->dev, p->p.first_lba, p->blocks, off, out, len, p->scratch, 2 * d->dev.block_size);
}

gk3_err gk3_part_write(const gk3_disk *d, const gk3_part *p, uint64_t off, const void *data, size_t len, void *back)
{
    uint32_t bs = d->dev.block_size;
    gk3_err e = gk3_blk_write_bytes_verify(&d->dev, p->p.first_lba, p->blocks, off, data, len, p->scratch, 2 * bs);
    if (e)
        return e;
    e = gk3_blk_read_bytes(&d->dev, p->p.first_lba, p->blocks, off, back, len, p->scratch, 2 * bs);
    if (e)
        return e;
    return gk3_memcmp(back, data, len) ? GK3_EVERIFY : GK3_OK;
}
