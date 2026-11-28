/*
 * OpeniBoot console client for Windows using WinUSB.
 */

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <setupapi.h>
#include <winusb.h>
#include <usbiodef.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <cstdarg>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

static constexpr USHORT OIB_VID = 0x0525;
static constexpr USHORT OIB_PID = 0x1280;
static constexpr DWORD USB_CHUNK = 512;
static constexpr unsigned long DEFAULT_ADDRESS = 0x09000000;
static constexpr std::string_view FILE_START = "ACM: Starting File: ";

using File = std::unique_ptr<FILE, decltype(&std::fclose)>;

struct WinUsbDevice {
    HANDLE fileHandle = INVALID_HANDLE_VALUE;
    WINUSB_INTERFACE_HANDLE winUsbHandle = nullptr;
    UCHAR bulkInPipeId = 0;
    UCHAR bulkOutPipeId = 0;
};

struct Readback {
    File file{nullptr, std::fclose};
    unsigned long address = 0;
    unsigned long length = 0;
    size_t remaining = 0;
    std::string header;

    bool consume(std::string_view bytes);
};

static std::atomic<bool> g_running{true};
static std::mutex g_fileMutex;
static Readback g_readback;

static void log_info(const char* format, ...) {
    va_list args;
    va_start(args, format);
    std::vfprintf(stderr, format, args);
    va_end(args);
}

static void print_bytes(std::string_view bytes) {
    if (!bytes.empty()) {
        std::fwrite(bytes.data(), 1, bytes.size(), stdout);
        std::fflush(stdout);
    }
}

bool Readback::consume(std::string_view bytes) {
    if (!file) {
        print_bytes(bytes);
        return true;
    }

    if (!remaining) {
        // WinUSB can split the header across reads or return it with file bytes.
        header.append(bytes.data(), bytes.size());
        size_t marker = header.find(FILE_START);
        if (marker == std::string::npos) {
            size_t keep = std::min(header.size(), FILE_START.size() - 1);
            size_t log = header.size() - keep;
            print_bytes(std::string_view(header).substr(0, log));
            header.erase(0, log);
            return true;
        }
        print_bytes(std::string_view(header).substr(0, marker));
        header.erase(0, marker);
        size_t newline = header.find('\n', FILE_START.size());
        if (newline == std::string::npos && header.size() <= 64)
            return true;
        if (newline == std::string::npos) {
            log_info("Malformed readback header.\n");
            return false;
        }

        const char* end = header.data() + newline;
        long receivedAddress = 0;
        long receivedLength = 0;
        auto parsed = std::from_chars(header.data() + FILE_START.size(), end, receivedAddress);
        if (parsed.ec != std::errc{} || parsed.ptr == end || *parsed.ptr != ' ' ||
            static_cast<unsigned long>(receivedAddress) != address) {
            log_info("Unexpected readback address.\n");
            return false;
        }
        parsed = std::from_chars(parsed.ptr + 1, end, receivedLength);
        if (parsed.ec != std::errc{} || parsed.ptr != end ||
            static_cast<unsigned long>(receivedLength) != length) {
            log_info("Unexpected readback length.\n");
            return false;
        }

        print_bytes(std::string_view(header).substr(0, newline + 1));
        bytes = std::string_view(header).substr(newline + 1);
        remaining = length;
    }

    size_t count = std::min(remaining, bytes.size());
    if (count && std::fwrite(bytes.data(), 1, count, file.get()) != count) {
        log_info("Could not finish writing the readback file.\n");
        return false;
    }
    remaining -= count;
    if (remaining == 0) {
        if (std::fclose(file.release()) != 0) {
            log_info("Could not close the completed readback file.\n");
            return false;
        }
        log_info("Readback saved (%lu bytes).\n", length);
        print_bytes(bytes.substr(count));
    }
    header.clear();
    return true;
}

static std::string findOibDevicePath() {
    HDEVINFO info = SetupDiGetClassDevsA(
        &GUID_DEVINTERFACE_USB_DEVICE, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (info == INVALID_HANDLE_VALUE)
        return {};

    char deviceId[32];
    std::snprintf(deviceId, sizeof(deviceId), "vid_%04x&pid_%04x", OIB_VID, OIB_PID);
    SP_DEVICE_INTERFACE_DATA interfaceData{};
    interfaceData.cbSize = sizeof(interfaceData);
    std::string result;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(info, nullptr,
             &GUID_DEVINTERFACE_USB_DEVICE, i, &interfaceData); ++i) {
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailA(info, &interfaceData, nullptr, 0, &required, nullptr);
        if (required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A))
            continue;

        std::vector<char> buffer(required);
        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_A>(buffer.data());
        detail->cbSize = sizeof(*detail);
        if (!SetupDiGetDeviceInterfaceDetailA(info, &interfaceData, detail, required, nullptr, nullptr))
            continue;

        std::string path = detail->DevicePath;
        std::string lower = path;
        for (char& ch : lower)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (lower.find(deviceId) != std::string::npos) {
            result = path;
            break;
        }
    }
    SetupDiDestroyDeviceInfoList(info);
    return result;
}

static void closeWinUsbDevice(WinUsbDevice& device) {
    if (device.winUsbHandle)
        WinUsb_Free(device.winUsbHandle);
    if (device.fileHandle != INVALID_HANDLE_VALUE)
        CloseHandle(device.fileHandle);
}

static bool openWinUsbDevice(WinUsbDevice& device) {
    std::string path = findOibDevicePath();
    if (path.empty()) {
        log_info("No WinUSB OpeniBoot device (VID_%04x&PID_%04x) found.\n", OIB_VID, OIB_PID);
        return false;
    }

    device.fileHandle = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (device.fileHandle == INVALID_HANDLE_VALUE) {
        log_info("Could not open the OpeniBoot device (%lu).\n", GetLastError());
        return false;
    }

    USB_INTERFACE_DESCRIPTOR descriptor{};
    if (!WinUsb_Initialize(device.fileHandle, &device.winUsbHandle) ||
        !WinUsb_QueryInterfaceSettings(device.winUsbHandle, 0, &descriptor)) {
        log_info("Could not initialize the WinUSB interface (%lu).\n", GetLastError());
        closeWinUsbDevice(device);
        return false;
    }

    for (UCHAR i = 0; i < descriptor.bNumEndpoints; ++i) {
        WINUSB_PIPE_INFORMATION pipe{};
        if (!WinUsb_QueryPipe(device.winUsbHandle, 0, i, &pipe) || pipe.PipeType != UsbdPipeTypeBulk)
            continue;
        if (pipe.PipeId & 0x80)
            device.bulkInPipeId = pipe.PipeId;
        else
            device.bulkOutPipeId = pipe.PipeId;
    }
    if (!device.bulkInPipeId || !device.bulkOutPipeId) {
        log_info("Bulk IN/OUT pipes not found.\n");
        closeWinUsbDevice(device);
        return false;
    }

    ULONG timeout = 1000;
    if (!WinUsb_SetPipePolicy(device.winUsbHandle, device.bulkInPipeId,
                             PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout) ||
        !WinUsb_SetPipePolicy(device.winUsbHandle, device.bulkOutPipeId,
                             PIPE_TRANSFER_TIMEOUT, sizeof(timeout), &timeout)) {
        log_info("Could not set the USB transfer timeout (%lu).\n", GetLastError());
        closeWinUsbDevice(device);
        return false;
    }

    log_info("OpeniBoot device opened: IN=0x%02X OUT=0x%02X\n",
             device.bulkInPipeId, device.bulkOutPipeId);
    return true;
}

static DWORD transfer(WinUsbDevice& device, UCHAR pipe, PUCHAR buffer, DWORD length,
                      DWORD& transferred, bool writing) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);
    if (!overlapped.hEvent)
        return GetLastError();

    auto operation = writing ? WinUsb_WritePipe : WinUsb_ReadPipe;
    BOOL complete = operation(device.winUsbHandle, pipe, buffer, length, &transferred, &overlapped);
    DWORD error = complete ? ERROR_SUCCESS : GetLastError();
    if (error == ERROR_IO_PENDING) {
        complete = WinUsb_GetOverlappedResult(device.winUsbHandle, &overlapped, &transferred, TRUE);
        error = complete ? ERROR_SUCCESS : GetLastError();
    }
    CloseHandle(overlapped.hEvent);
    return error;
}

static bool sendBuffer(WinUsbDevice& device, std::string_view bytes) {
    while (!bytes.empty()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size(), USB_CHUNK));
        DWORD sent = 0;
        auto* data = reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data()));
        DWORD error = transfer(device, device.bulkOutPipeId, data, chunk, sent, true);
        if (error != ERROR_SUCCESS || sent == 0 || sent > chunk) {
            log_info("USB write failed (%lu, %lu of %lu bytes sent).\n", error, sent, chunk);
            return false;
        }
        bytes.remove_prefix(sent);
    }
    return true;
}

static bool sendFile(WinUsbDevice& device, const std::string& filename, unsigned long address) {
    FILE* handle = nullptr;
    if (fopen_s(&handle, filename.c_str(), "rb") != 0) {
        log_info("Could not open %s.\n", filename.c_str());
        return true;
    }
    File file(handle, std::fclose);
    long size = std::fseek(file.get(), 0, SEEK_END) == 0 ? std::ftell(file.get()) : -1;
    if (size <= 0 || std::fseek(file.get(), 0, SEEK_SET) != 0) {
        log_info("Could not read a nonempty upload file within the OpeniBoot size limit.\n");
        return true;
    }

    char command[64];
    std::snprintf(command, sizeof(command), "sendfile 0x%lX %ld\n", address, size);
    if (!sendBuffer(device, command))
        return false;

    char buffer[4096];
    size_t remaining = static_cast<size_t>(size);
    while (remaining) {
        size_t want = std::min(remaining, sizeof(buffer));
        if (std::fread(buffer, 1, want, file.get()) != want) {
            log_info("Upload interrupted while reading %s.\n", filename.c_str());
            return false;
        }
        if (!sendBuffer(device, std::string_view(buffer, want)))
            return false;
        remaining -= want;
    }
    return true;
}

static bool getFile(WinUsbDevice& device, const std::string& filename,
                    unsigned long address, unsigned long size) {
    {
        std::lock_guard<std::mutex> lock(g_fileMutex);
        if (g_readback.file) {
            log_info("A RAM readback is already in progress.\n");
            return true;
        }
        FILE* handle = nullptr;
        if (fopen_s(&handle, filename.c_str(), "wb") != 0) {
            log_info("Could not open %s for writing.\n", filename.c_str());
            return true;
        }
        g_readback.file.reset(handle);
        g_readback.address = address;
        g_readback.length = size;
        g_readback.remaining = 0;
        g_readback.header.clear();
    }
    char command[64];
    std::snprintf(command, sizeof(command), "recvfile 0x%lX %lu\n", address, size);
    return sendBuffer(device, command);
}

static bool outputLoop(WinUsbDevice& device) {
    UCHAR buffer[USB_CHUNK];
    while (g_running) {
        DWORD received = 0;
        DWORD error = transfer(device, device.bulkInPipeId, buffer, USB_CHUNK, received, false);
        if (error == ERROR_SEM_TIMEOUT || error == ERROR_TIMEOUT)
            continue;
        if (error != ERROR_SUCCESS) {
            if (g_running)
                log_info("USB read failed (%lu). Press Enter to exit the client.\n", error);
            return false;
        }
        if (received == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        std::lock_guard<std::mutex> lock(g_fileMutex);
        if (!g_readback.consume(std::string_view(reinterpret_cast<char*>(buffer), received)))
            return false;
    }
    return true;
}

static bool readNumber(const std::string& text, unsigned long& value) {
    if (text.empty() || text.front() < '0' || text.front() > '9')
        return false;
    char* end;
    errno = 0;
    value = std::strtoul(text.c_str(), &end, 0);
    return errno == 0 && end == text.data() + text.size();
}

static bool transferCommand(WinUsbDevice& device, const std::string& line) {
    bool readback = line.front() == '~';
    std::string filename = line.substr(1);
    unsigned long size = 0;
    if (readback) {
        size_t colon = filename.rfind(':');
        if (colon == std::string::npos || !readNumber(filename.substr(colon + 1), size) ||
            size == 0 || size > LONG_MAX) {
            log_info("Readback syntax: ~file[@address]:size\n");
            return true;
        }
        filename.resize(colon);
    }
    unsigned long address = DEFAULT_ADDRESS;
    size_t at = filename.rfind('@');
    if (at != std::string::npos) {
        if (!readNumber(filename.substr(at + 1), address)) {
            log_info("Invalid OpeniBoot address.\n");
            return true;
        }
        filename.resize(at);
    }
    if (filename.empty()) {
        log_info("Specify a file path.\n");
        return true;
    }
    return readback ? getFile(device, filename, address, size) : sendFile(device, filename, address);
}

static bool inputLoop(WinUsbDevice& device) {
    std::string line;
    while (g_running && std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (!g_running || line == ":quit")
            break;
        if (line.empty())
            continue;
        if (line.front() == '!' || line.front() == '~') {
            if (!transferCommand(device, line))
                return false;
        } else {
            line += '\n';
            if (!sendBuffer(device, line))
                return false;
        }
    }
    return true;
}

int main() {
    WinUsbDevice device;
    if (!openWinUsbDevice(device))
        return 1;

    log_info("OiB client connected (WinUSB).\n");
    log_info("!<file>[@address]        send file\n");
    log_info("~<file>[@address]:<size> receive file\n");
    log_info(":quit                    exit\n");

    bool outputOk = true;
    std::thread reader([&] {
        outputOk = outputLoop(device);
        g_running = false;
    });
    bool inputOk = sendBuffer(device, "\n") && inputLoop(device);
    g_running = false;
    reader.join();
    closeWinUsbDevice(device);
    if (g_readback.file)
        log_info("RAM readback ended before the requested file was complete.\n");
    return inputOk && outputOk && !g_readback.file ? 0 : 1;
}
