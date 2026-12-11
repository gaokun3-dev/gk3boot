/* gk3keys：电源键与音量键的电平（见 gk3keys.h）。从第二级菜单的 gk3_menu_held 抽出来，加上电源键。 */
#include "gk3keys.h"

static const EFI_GUID guid_pmic_pwron = {0x9ba45b66, 0xefa4, 0x441c, {0xa3, 0xe4, 0xed, 0x22, 0x24, 0x78, 0x6b, 0xe2}};
static const EFI_GUID guid_pmic_gpio = {0x4bc5c6d7, 0x4ca4, 0x8835, {0xd1, 0xbc, 0xd2, 0x9c, 0xc2, 0x02, 0x5d, 0x4a}};
typedef EFI_STATUS (EFIAPI *pon_rt_fn)(UINT32 pmic, UINT32 irq, BOOLEAN *on);
typedef EFI_STATUS (EFIAPI *gpio_rd_fn)(UINT32 pmic, UINT32 gpio, UINT32 kind, UINT8 *val);

/* PwrOn 的实时状态：irq 0 = 电源键（KPDPWR），1 = RESIN（音量下） */
static bool pon_on(uint8_t *pwron, UINT32 irq)
{
    BOOLEAN on = 0;
    if (!pwron || EFI_ERROR((*(pon_rt_fn *)(pwron + 0x18))(0, irq, &on)))
        return false;
    return on != 0;
}

unsigned gk3_keys_read(unsigned which)
{
    uint8_t *pwron = NULL, *gpio = NULL;
    unsigned got = 0;
    if ((which & (GK3_KEY_POWER | GK3_KEY_DOWN)) &&
        (EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&guid_pmic_pwron, NULL, (void **)&pwron)) || !pwron))
        pwron = NULL;
    if ((which & GK3_KEY_POWER) && pon_on(pwron, 0))
        got |= GK3_KEY_POWER;
    if ((which & GK3_KEY_DOWN) && pon_on(pwron, 1))
        got |= GK3_KEY_DOWN;
    if (which & GK3_KEY_UP) {
        UINT8 level = 1;
        if (!EFI_ERROR(gk3_bs->LocateProtocol((EFI_GUID *)&guid_pmic_gpio, NULL, (void **)&gpio)) && gpio &&
            !EFI_ERROR((*(gpio_rd_fn *)(gpio + 0x38))(1, 5, 0, &level)) && level != 1)
            got |= GK3_KEY_UP;
    }
    return got;
}
