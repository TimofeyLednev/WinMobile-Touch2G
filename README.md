# Windows Mobile 5.0 on iPod touch 2G

Boot the Windows Mobile 5.0 Pocket PC shell from RAM on the second-generation
iPod touch (N72AP, S5L8720). The port uses a Windows CE 5.0 ARM kernel with N72AP
display and touch drivers. The Pocket PC shell, programs, and resources come
from Microsoft's Windows Mobile 5.0 Device Emulator firmware.

The patch adds the `iPodTouch2GCE` OpeniBoot target and the Zephyr2 touch power
command. The RAM-boot steps begin with that build running at its USB console.

## Documentation

For detailed, step-by-step instructions on how to build OpeniBoot, load it onto the device, prepare the Windows Mobile image, and boot it, please read the **[Tutorial](TUTORIAL.md)**.

## Credits

The OpeniBoot patch (for modern gcc) follows OpeniBoot's GNU General Public License v3.
[Upstream OpeniBoot](https://github.com/tuckerwales/openiBoot) | [License](licenses/openiboot-GPL-3.0.txt)

The LCD boot console uses the public-domain font8x8 glyphs.
[font8x8](https://github.com/dhepper/font8x8)

> AI assisted project
