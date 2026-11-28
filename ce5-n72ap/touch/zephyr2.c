#include "zephyr2.h"

#define BOOT_HZ       83000u
#define FIRMWARE_HZ 4500000u
#define REPORT_HZ   2000000u
#define BOOT_ACK       0x4BC1u
#define REGISTER_ACK   0x4AD1u
#define CAL_ADDRESS    0x400200u
#define CAL_CHUNK      0x3F0u
#define COMMAND_BYTES       16u
#define FRAME_HEADER_BYTES  24u
#define CONTACT_MIN_BYTES   22u

static DWORD Sum(const BYTE *data, DWORD size)
{
    DWORD total = 0;
    while (size-- != 0)
        total += *data++;
    return total;
}

static WORD GetLE16(const BYTE *p)
{
    return (WORD)(p[0] | ((WORD)p[1] << 8));
}

static DWORD GetLE32(const BYTE *p)
{
    return GetLE16(p) | ((DWORD)GetLE16(p + 2) << 16);
}

static void PutLE16(BYTE *p, DWORD value)
{
    p[0] = (BYTE)value;
    p[1] = (BYTE)(value >> 8);
}

static void PutBE16(BYTE *p, DWORD value)
{
    p[0] = (BYTE)(value >> 8);
    p[1] = (BYTE)value;
}

/* HBPP puts the low 16-bit word of a 32-bit value on the wire first. */
static void PutBoot32(BYTE *p, DWORD value)
{
    PutBE16(p, value);
    PutBE16(p + 2, value >> 16);
}

static BOOL ReadBootAck(BOOL extended, DWORD *value)
{
    static const BYTE command[] = { 0x1A, 0xA1, 0x18, 0xE1, 0x18, 0xE1, 0x18, 0xE1 };
    BYTE answer[sizeof(command)];
    if (!TouchSpiTransfer(command, answer, extended ? sizeof(command) : 2, BOOT_HZ, 10))
        return FALSE;
    if (extended)
        *value = ((DWORD)answer[4] << 24) | ((DWORD)answer[5] << 16) |
                 ((DWORD)answer[2] << 8) | answer[3];
    else
        *value = ((DWORD)answer[0] << 8) | answer[1];
    return TRUE;
}

static BOOL Upload(const BYTE *data, DWORD size)
{
    DWORD attempt, ack;
    for (attempt = 0; attempt < 5 && TouchSpiPause(0); ++attempt) {
        if (!TouchSpiTransfer(data, NULL, size, FIRMWARE_HZ, 0))
            continue;
        TouchSpiDelay(300);
        if (ReadBootAck(FALSE, &ack) && ack == BOOT_ACK)
            return TRUE;
    }
    return FALSE;
}

static BOOL UploadCalibration(Z2Controller *controller, const BYTE *data, DWORD size)
{
    DWORD offset = 0;
    DWORD address = CAL_ADDRESS;
    BYTE *packet = controller->transmit;

    while (offset < size) {
        DWORD i, count = size - offset, padded;
        if (count > CAL_CHUNK)
            count = CAL_CHUNK;
        padded = (count + 3) & ~3u;
        PutBE16(packet, 0x18E1);
        PutBE16(packet + 2, 0x3001);
        PutBE16(packet + 4, padded / 4);
        PutBoot32(packet + 6, address);
        PutBE16(packet + 10, Sum(packet + 4, 6));
        ZeroMemory(packet + 12, padded);
        for (i = 0; i < count; ++i)
            packet[12 + (i ^ 1)] = data[offset + i];
        PutBoot32(packet + 12 + padded, Sum(packet + 12, padded));
        if (!Upload(packet, padded + 16))
            return FALSE;
        offset += count;
        address += padded;
    }
    return TRUE;
}

static BOOL WriteBootRegister(DWORD address, DWORD value, DWORD mask)
{
    BYTE packet[16];
    DWORD ack;
    PutBE16(packet, 0x1E33);
    PutBoot32(packet + 2, address);
    PutBoot32(packet + 6, mask);
    PutBoot32(packet + 10, value);
    PutBE16(packet + 14, Sum(packet + 2, 12));
    return TouchSpiTransfer(packet, NULL, sizeof(packet), BOOT_HZ, 10) &&
           ReadBootAck(FALSE, &ack) && ack == REGISTER_ACK;
}

static BOOL CalibrateAndRun(void)
{
    static const BYTE calibrate[] = { 0x1F, 0x01 };
    BYTE run[12] = { 0x1D, 0x53, 0x18, 0, 0x10, 0, 0, 1, 0, 0 };
    BYTE versionCommand[8];
    DWORD version, ack;

    PutBE16(versionCommand, 0x1C73);
    PutBoot32(versionCommand + 2, 0x10008FFC);
    PutBE16(versionCommand + 6, Sum(versionCommand + 2, 4));
    if (!TouchSpiTransfer(versionCommand, NULL, sizeof(versionCommand), BOOT_HZ, 10) ||
        !ReadBootAck(TRUE, &version) || version == 0 || version == 0xFFFFFFFFu)
        return FALSE;
    if (version != 0x5A020028 && version != 0x5A02002A) {
        if (!WriteBootRegister(0x10001C04, 0x16E4, 0x1FFF) ||
            !WriteBootRegister(0x10001C08, 0x840000, 0xFF0000) ||
            !WriteBootRegister(0x1000300C, 0x05, 0x85) ||
            !WriteBootRegister(0x1000304C, 0x20, 0xFFFFFFFFu))
            return FALSE;
    }
    PutBE16(run + 10, Sum(run + 2, 8));
    return TouchSpiTransfer(calibrate, NULL, sizeof(calibrate), BOOT_HZ, 10) &&
           TouchSpiPause(65) && ReadBootAck(TRUE, &ack) &&
           TouchSpiTransfer(run, NULL, sizeof(run), BOOT_HZ, 10) && TouchSpiPause(1);
}

static void MakeCommand(BYTE *command, BYTE opcode, BYTE argument, DWORD length)
{
    ZeroMemory(command, COMMAND_BYTES);
    command[0] = opcode;
    command[1] = argument;
    PutLE16(command + 3, length);
    PutLE16(command + 14, Sum(command, 14));
}

static BOOL CommandChecksum(const BYTE *answer)
{
    return GetLE16(answer + 14) == Sum(answer, 14);
}

static BOOL GetInterface(Z2Controller *controller)
{
    BYTE command[COMMAND_BYTES], reply[COMMAND_BYTES];
    DWORD attempt;
    MakeCommand(command, 0xE2, 0, 0);
    for (attempt = 0; attempt < 11; ++attempt) {
        if (TouchSpiTransfer(command, reply, sizeof(command), BOOT_HZ, 10) &&
            attempt != 0 && reply[0] == 0xE2 && CommandChecksum(reply)) {
            controller->maxPacket = GetLE16(reply + 3);
            if (controller->maxPacket > Z2_PACKET_BYTES - 5)
                controller->maxPacket = Z2_PACKET_BYTES - 5;
            return controller->maxPacket >= FRAME_HEADER_BYTES;
        }
        if (!TouchSpiPause(5))
            break;
    }
    return FALSE;
}

static BOOL ReadReport(Z2Controller *controller, BYTE report, BYTE *result, DWORD wanted)
{
    BYTE *command = controller->transmit;
    BYTE *reply = controller->receive;
    DWORD attempt, size = 0;

    MakeCommand(command, 0xE3, report, 0);
    for (attempt = 0; attempt < 4; ++attempt) {
        if (TouchSpiTransfer(command, reply, COMMAND_BYTES, BOOT_HZ, 10) &&
            reply[0] == 0xE3 && reply[2] == 0 && CommandChecksum(reply)) {
            size = GetLE16(reply + 3);
            break;
        }
    }
    if (size < wanted || size > Z2_PACKET_BYTES - 8)
        return FALSE;

    for (attempt = 0; attempt < 4; ++attempt) {
        DWORD replyBytes = size < 12 ? COMMAND_BYTES : size + 5;
        ZeroMemory(command, replyBytes);
        MakeCommand(command, size < 12 ? 0xE6 : 0xE7, report, size);
        if (!TouchSpiTransfer(command, NULL, COMMAND_BYTES, BOOT_HZ, 10))
            continue;
        TouchSpiDelay(25);
        if (size >= 12) {
            DWORD checksum = Sum(command, 5);
            command[14] = command[15] = 0;
            PutLE16(command + size + 3, checksum);
        }
        command[2] = 1;
        if (TouchSpiTransfer(command, reply, replyBytes, BOOT_HZ, 10) &&
            GetLE16(reply + replyBytes - 2) == (WORD)Sum(reply, replyBytes - 2)) {
            CopyMemory(result, reply + 3, wanted);
            return TRUE;
        }
    }
    return FALSE;
}

BOOL Z2Boot(Z2Controller *controller, const BYTE *firmware, DWORD firmwareSize,
            const BYTE *calibration, DWORD calibrationSize)
{
    static const BYTE prime[16] = {
        0x1A, 0xA1, 0x18, 0xE1, 0x18, 0xE1, 0x18, 0xE1,
        0x18, 0xE1, 0x18, 0xE1, 0x18, 0xE1, 0x18, 0xE1
    };
    BYTE report[8];
    DWORD attempt, x, y;

    if (firmwareSize == 0 || firmwareSize > Z2_MAX_FIRMWARE ||
        calibrationSize == 0 || calibrationSize > Z2_MAX_CALIBRATION)
        return FALSE;

    ZeroMemory(controller, sizeof(*controller));
    for (attempt = 0; attempt < 4; ++attempt) {
        TouchSpiReset(TRUE);
        if (!TouchSpiPause(200))
            return FALSE;
        TouchSpiTransfer(prime, NULL, sizeof(prime), BOOT_HZ, 5);
        TouchSpiReset(FALSE);
        if (!TouchSpiPause(15))
            return FALSE;
        TouchSpiTransfer(prime, NULL, sizeof(prime), BOOT_HZ, 5);
        if (Upload(firmware, firmwareSize))
            break;
    }
    if (attempt == 4 || !UploadCalibration(controller, calibration, calibrationSize) ||
        !CalibrateAndRun() || !GetInterface(controller))
        return FALSE;

    if (!ReadReport(controller, 0xD3, report, 5))
        return FALSE;
    controller->alternateToken = (((WORD)report[3] << 8) | report[4]) > 0x23;
    controller->sensorWidth = 5000;
    controller->sensorHeight = 7500;
    if (ReadReport(controller, 0xD9, report, 8)) {
        x = GetLE32(report);
        y = GetLE32(report + 4);
        if (x < 9000 && y < 13850) {
            controller->sensorWidth = (9000 - x) * 84 / 73;
            controller->sensorHeight = (13850 - y) * 84 / 73;
        }
    }
    controller->frameToken = 1;
    controller->frameSynchronized = TRUE;
    return TRUE;
}

static BOOL QueryFrame(Z2Controller *controller, DWORD *size)
{
    BYTE request[COMMAND_BYTES], reply[COMMAND_BYTES];
    MakeCommand(request, controller->alternateToken ? 0xEB : 0xEA, controller->frameToken, 0);
    if (!TouchSpiTransfer(request, reply, sizeof(request), REPORT_HZ, 0) ||
        (reply[0] & 0xF0) != 0xE0 || !CommandChecksum(reply))
        return FALSE;
    *size = GetLE16(reply + 1);
    return *size <= controller->maxPacket;
}

static BOOL DecodeContact(const BYTE *frame, DWORD size, Z2Contact *point)
{
    DWORD i, header, stride;
    const BYTE *finger;
    if (size < FRAME_HEADER_BYTES || (frame[0] != 0x43 && frame[0] != 0x44))
        return FALSE;
    header = frame[2];
    stride = frame[17];
    if (header < FRAME_HEADER_BYTES || header > size ||
        (frame[16] != 0 && (stride < CONTACT_MIN_BYTES || frame[16] > (size - header) / stride)))
        return FALSE;
    finger = frame + header;
    for (i = 0; i < frame[16]; ++i, finger += stride) {
        if ((!point->down || point->id == finger[0]) &&
            GetLE16(finger + 18) != 0 && GetLE16(finger + 20) != 0) {
            point->down = TRUE;
            point->id = finger[0];
            point->x = (SHORT)GetLE16(finger + 4);
            point->y = (SHORT)GetLE16(finger + 6);
            return TRUE;
        }
    }
    point->down = FALSE;
    return TRUE;
}

Z2FrameResult Z2ReadContact(Z2Controller *controller, Z2Contact *contact)
{
    BYTE *request = controller->transmit;
    BYTE *reply = controller->receive;
    DWORD size, payload;
    Z2FrameResult result = Z2_NO_FRAME;
    BOOL retryQuery = controller->alternateToken && !controller->frameSynchronized;

    controller->frameSynchronized = FALSE;
    if ((retryQuery && !QueryFrame(controller, &size)) || !QueryFrame(controller, &size))
        return Z2_FRAME_ERROR;
    if (size != 0) {
        size += 5;
        if (size < 7)
            return Z2_FRAME_ERROR;
        ZeroMemory(request, size < COMMAND_BYTES ? COMMAND_BYTES : size);
        request[0] = controller->alternateToken ? 0xEB : 0xEA;
        request[1] = controller->frameToken;
        request[2] = 1;
        PutLE16(request + size - 2, Sum(request, 14));
        if (!TouchSpiTransfer(request, reply, size, REPORT_HZ, 0) ||
            (reply[0] != 0xEA && !(controller->alternateToken && reply[0] == 0xEB)) ||
            (Sum(reply, 5) & 0xFF) != 0)
            return Z2_FRAME_ERROR;
        payload = GetLE16(reply + 2);
        if (payload > 2) {
            if (payload > size - 5 ||
                GetLE16(reply + size - 2) != (WORD)Sum(reply + 5, payload - 2) ||
                !DecodeContact(reply + 5, payload - 2, contact))
                return Z2_FRAME_ERROR;
            result = Z2_FRAME_VALID;
        }
    }

    controller->frameSynchronized = TRUE;
    if (controller->alternateToken)
        controller->frameToken = controller->frameToken == 1 ? 2 : 1;
    return result;
}
