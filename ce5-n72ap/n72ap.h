#ifndef N72AP_H
#define N72AP_H

#include <windows.h>

#define N72_FRAMEBUFFER_PA  0x0FC00000u
#define N72_LCD_WIDTH       320u
#define N72_LCD_HEIGHT      480u
#define N72_ROM_BASE        0x81000000u
#define N72_ROM_LIMIT       0x82000000u
#define N72_SPLASH_OFFSET   0x50u
#define N72_SPLASH_MAGIC    0x5332374Eu /* N72S */
#define N72_SPLASH_INDEXED  0x5032374Eu /* N72P */
#define N72_IOCTL_CLAIM_LCD CTL_CODE(FILE_DEVICE_HAL, 2048, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define N72_VIC0_PA         0x38E00000u
#define N72_VIC1_PA         0x38E01000u
#define N72_TIMER_PA        0x3C700000u
#define N72_CHIP_INFO_PA    0x3D100008u
#define N72_TIMER_IRQ       7u

void N72Log(const char *message);
void N72LogHex(DWORD value);
void N72ClaimLcd(void);
void N72ClearBootSplash(void);
DWORD N72CpuId(void);
void N72RemoveBootIdentity(void);
void N72DrainWrites(void);
BOOL N72StartTimer(void);
DWORD N72WaitForTimerCompare(void);
DWORD N72AcknowledgeTimer(void);
DWORD N72TimerInterrupt(DWORD status);

#endif
