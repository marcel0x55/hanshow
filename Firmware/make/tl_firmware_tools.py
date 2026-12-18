import argparse
import base64
import binascii
import copy
import hashlib
import inspect
import io
import os
import shlex
import struct
import sys
import time
import zlib
import string


__version__ = "0.1 dev"

PYTHON2 = sys.version_info[0] < 3  # True if on pre-Python 3


def add_crc(args):
    fp = open(args.filename, "r+b")
    fp.seek(0, 0)
    file_content = fp.read()
    crc32_result = zlib.crc32(file_content) & 0xffffffff

    if len(file_content) >= 0x20:
        magic = struct.unpack('<I', file_content[0x08:0x0c])[0]
        icload = struct.unpack('<I', file_content[0x0c:0x10])[0]
        if magic == 0x544c4e4b:
            ret_ram_bytes = (icload & 0xffff) * 16
            print("32KB Retention SRAM used: %d / 32768 bytes" % ret_ram_bytes)
            if ret_ram_bytes > 32768:
                fp.close()
                sys.stderr.write("ERROR: 32KB Retention SRAM overflow (%d > 32768 bytes)!\n" % ret_ram_bytes)
                sys.exit(1)

    total_size = len(file_content) + 4
    print("Flash Image Size: %d / 131072 bytes (BLE OTA limit)" % total_size)
    if total_size > 131072:
        fp.close()
        sys.stderr.write("ERROR: Firmware exceeds 128KB BLE OTA bank limit (%d > 131072 bytes)!\n" % total_size)
        sys.exit(1)
    elif total_size > 130816:
        print("WARNING: Image touches page 511 (0x3FF00). Older OTA handlers block writes >= 0x3FF00 (max 130816 B).")

    fp.seek(0, 2)
    fp.write(struct.pack('>I', crc32_result))

    print("Firmware CRC32: " + hex(crc32_result))

    fp.close()

def  combine(args) :
    ub = open(args.uart_boot, "rb")
    sf = open(args.src_firmware, "rb")
    df = open(args.dst_firmware, "w+b")

    df.write(ub.read())
    ub.close()

    df.seek(0x4000,0)
    sf.seek(0x4000,0)

    df.write(sf.read())

    df.seek(0x2c000,0)
    sf.seek(0x00000,0)

    df.write(sf.read(0x4000))
    sf.close()

    df.seek(0, 0)
    file_content = df.read()
    crc32_result = zlib.crc32(file_content) & 0xffffffff

    df.seek(0, 2)
    df.write(struct.pack('>I', crc32_result))

    print("Firmware CRC32: " + hex(crc32_result))

    df.close()  


def main(custom_commandline=None):

    parser = argparse.ArgumentParser(description='tl_fireware_tools.py v%s - Telink BLE Firmware Utility' % __version__)

    subparsers = parser.add_subparsers(dest='operation', help='Run tl_fireware_tools.py -h for additional help')
    
    add_crc = subparsers.add_parser('add_crc', help='Add CRC32 check to the file tail')
    add_crc.add_argument('filename', help='Firmware image')

    combine = subparsers.add_parser('combine', help='Combine Firmware with uart_boot')
    combine.add_argument('uart_boot', help='uart_boot firmware image')
    combine.add_argument('src_firmware', help='source firmware image')
    combine.add_argument('dst_firmware', help='target firmware image')


    args = parser.parse_args(custom_commandline)

    print('tl_fireware_tools.py v%s' % __version__)
    
    if args.operation is None:
        parser.print_help()
        sys.exit(1)

    operation_func = globals()[args.operation]

    operation_func(args)


def _main():
    #try:
    main()
    # except FatalError as e:
    #     print('\nA fatal error occurred: %s' % e)
    #     sys.exit(2)


if __name__ == '__main__':
    _main()