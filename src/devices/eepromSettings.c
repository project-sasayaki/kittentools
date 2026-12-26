#include <stdint.h>
#include <string.h>
#include <winsock2.h>
#include "eepromSettings.h"
#include "../config/config.h"
#include "../log/log.h"
#include "../utils/Crc.h"

#define fix_crc(block)                                                              \
    do {                                                                            \
        (block).m_Crc = amiCrc32RCalc(sizeof(block) - 4, (uint8_t*)(&(block)) + 4); \
    } while (0)

unsigned char eepromBuffer[1024];

int createStaticSection()
{
    AM_SYSDATAwH_STATIC Static = {
        .m_Region = Config.sysconf.region & (1 | 2 | 4 | 8),
        .m_Rental = 0,
    };
    ZeroMemory(Static.m_strSerialId, sizeof Static.m_strSerialId);
    DWORD len = strlen(Config.sysconf.keychip_serial);
    if (len > sizeof Static.m_strSerialId - 1)
        len = sizeof Static.m_strSerialId - 1;
    memcpy(Static.m_strSerialId, Config.sysconf.keychip_serial, len);
    fix_crc(Static);
    memcpy(&eepromBuffer[AM_SYSDATAwH_STATIC_REG], &Static, sizeof Static);
    memcpy(&eepromBuffer[AM_SYSDATAwH_STATIC_DUP], &Static, sizeof Static);
    return 0;
}

int createEthSection()
{

    AM_SYSDATAwH_NETWORK_ETH0 NetEth0 = { 0 };

    NetEth0.m_Eth.m_Flag = 1;  // TODO: Allow DHCP
    NetEth0.m_Eth.m_IpAddress = inet_addr("10.0.0.1");
    NetEth0.m_Eth.m_SubnetMask = inet_addr("255.255.255.0");
    NetEth0.m_Eth.m_Gateway = inet_addr("0.0.0.0");
    NetEth0.m_Eth.m_PrimaryDns = inet_addr("0.0.0.0");
    NetEth0.m_Eth.m_SecondaryDns = inet_addr("0.0.0.0");

    fix_crc(NetEth0);
    memcpy(&eepromBuffer[AM_SYSDATAwH_NETWORK_ETH0_REG], &NetEth0, sizeof NetEth0);
    memcpy(&eepromBuffer[AM_SYSDATAwH_NETWORK_ETH0_DUP], &NetEth0, sizeof NetEth0);

    // TODO: Does anything ever use ETH1?
    AM_SYSDATAwH_NETWORK_ETH1 NetEth1 = { 0 };
    fix_crc(NetEth1);
    memcpy(&eepromBuffer[AM_SYSDATAwH_NETWORK_ETH1_REG], &NetEth1, sizeof NetEth1);
    memcpy(&eepromBuffer[AM_SYSDATAwH_NETWORK_ETH1_DUP], &NetEth1, sizeof NetEth1);
    return 0;
}

int createCreditSection()
{
    AM_SYSDATAwH_CREDIT Credit = {
        .Unk1 = 9,
        .Unk2 = 9,
        .Unk3 = 1,
        .m_Config = {
            .ChuteType = 0,
            .ServiceType = 1,
            .Operation = Config.Coins.freeplay,
            .CoinRate = {1, 1},
            .BonusAdder = 0,
            .CreditRate = Config.Coins.credit_rate,
            .Cost = {
                Config.Coins.start, 
                Config.Coins.continues,
                Config.Coins.card, 
                Config.Coins.car,
                1, // D.Net Subscribe
                1, // D.Coin Level 1
                1, // D.Coin Level 2
                1  // D.Coin Level 3
            }
        },
    };

    fix_crc(Credit);
    memcpy(&eepromBuffer[AM_SYSDATAwH_CREDIT_REG], &Credit, sizeof Credit);
    memcpy(&eepromBuffer[AM_SYSDATAwH_CREDIT_DUP], &Credit, sizeof Credit);
    return 0;
}

/* Clobber EEPROM with our user settings */
void eepromFixup() {
    createStaticSection();
    createEthSection();
    createCreditSection();
}

#define ID5_USER_RECORD_REG        0x1000
#define ID5_USER_RECORD_DUP        0x1070
#define ID5_USER_RECORD_SIZE       0x70
#define ID5_USER_RECORD_SEAT_OFFSET 0x2F

static const char* seatName(int seat)
{
    static const char* names[] = {"SINGLE", "A1", "A2", "B1", "B2", "C1", "C2", "D1", "D2"};
    return names[seat];
}

static bool patchUserRecord(FILE* eeprom, long offset, int seat)
{
    unsigned char record[ID5_USER_RECORD_SIZE];
    uint32_t crc;
    uint32_t stored;
    bool all_zero = true;

    if (fseek(eeprom, offset, SEEK_SET) != 0)
        return false;
    if (fread(record, 1, sizeof record, eeprom) != sizeof record)
        return false; /* fresh or short EEPROM: no record yet */

    for (size_t i = 0; i < sizeof record; i++) {
        if (record[i] != 0) {
            all_zero = false;
            break;
        }
    }
    if (all_zero)
        return false; /* fresh EEPROM: the game has not written its record yet */

    for (int i = 4; i < 11; i++) {
        if (record[i] < 0x20 || record[i] > 0x7e) {
            log_warn(plfEeprom, "EEPROM user record at %lx has a malformed UniqId, skipped.", offset);
            return false;
        }
    }
    if (record[11] != '\0') {
        log_warn(plfEeprom, "EEPROM user record at %lx has a malformed UniqId, skipped.", offset);
        return false;
    }
    memcpy(&stored, record, sizeof stored);
    crc = amiCrc32RCalc(sizeof record - 4, record + 4);
    if (stored != crc) {
        log_warn(plfEeprom, "EEPROM user record at %lx has a bad CRC (stored %08x, calc %08x), skipped.",
                 offset, stored, crc);
        return false;
    }

    record[ID5_USER_RECORD_SEAT_OFFSET] = (unsigned char)seat;
    crc = amiCrc32RCalc(sizeof record - 4, record + 4);
    memcpy(record, &crc, sizeof crc);

    if (fseek(eeprom, offset, SEEK_SET) != 0)
        return false;
    if (fwrite(record, 1, sizeof record, eeprom) != sizeof record) {
        log_error(plfEeprom, "Failed writing seat to user record at %lx.", offset);
        return false;
    }
    return true;
}

static void writeSeatConfig(FILE* eeprom)
{
    int seat = Config.sysconf.seat;

    if (seat < 0 || seat > 8) {
        log_error(plfEeprom, "Invalid seat %d, keeping EEPROM record (0 = SINGLE, 1-8 = A1-D2).", seat);
        return;
    }
    /* Both records must be evaluated, so no short-circuiting: */
    bool main = patchUserRecord(eeprom, ID5_USER_RECORD_REG, seat);
    bool dup = patchUserRecord(eeprom, ID5_USER_RECORD_DUP, seat);
    if (main || dup)
        log_info(plfEeprom, "Seat set to %s (%d) in the EEPROM user record.", seatName(seat), seat);
    else
        log_info(plfEeprom, "No EEPROM user record yet; seat %s (%d) applies after the first game run.",
                 seatName(seat), seat);
}

int writeSectiontoFile(FILE* file)
{
    return fwrite(eepromBuffer, sizeof(eepromBuffer), 1, file);
}

int eepromSettingsInit()
{
    FILE* eeprom = fopen(Config.path.eeprom_path, "r+b");
    if (eeprom == NULL)
    {
        log_error(plfEeprom, "EEPROM file not found, building default EEPROM file.");
        eeprom = fopen(Config.path.eeprom_path, "w+b");
        if (eeprom == NULL)
        {
            log_error(plfEeprom, "Cannot create EEPROM file.");
            return -1;
        }
    }
    eepromFixup();
    fwrite(eepromBuffer, sizeof(eepromBuffer), 1, eeprom);
    writeSeatConfig(eeprom);
    fclose(eeprom);
    return 0;
}
