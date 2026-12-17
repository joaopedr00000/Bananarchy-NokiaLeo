import usb.core                 # pyusb
import usb.util
import sys
import time


def edl_com_ports(vid=0x05c6, pid=0x9008):
    if sys.platform != 'win32':
        return []
    from serial.tools import list_ports
    return [p for p in list_ports.comports() if p.vid == vid and p.pid == pid]


class SerialEDL:
    """Qualcomm QDLoader COM transport; no USB control transfers or ZLP."""
    is_serial = True
    def __init__(self, port, timeout_ms):
        import serial
        self.timeout_ms = timeout_ms
        settings = dict(baudrate=115200, timeout=timeout_ms/1000,
                        write_timeout=timeout_ms/1000, xonxoff=False,
                        rtscts=False, dsrdtr=False)
        # PySerial's Windows open purges RX and TX. QDLoader may already
        # have queued the one-shot Sahara HELLO during PnP enumeration.
        # Preserve RX during this open only, following QDL's qud backend.
        if sys.platform == "win32":
            from serial import win32
            purge = win32.PurgeComm
            def tx_only(handle, flags):
                return purge(handle, int(flags) & ~(win32.PURGE_RXCLEAR | win32.PURGE_RXABORT))
            win32.PurgeComm = tx_only
            try:
                self.port = serial.Serial(port, **settings)
            finally:
                win32.PurgeComm = purge
            print("[+] QDLoader COM opened without clearing incoming Sahara bytes.")
        else:
            self.port = serial.Serial(port, **settings)
        self.connected = True

    def write(self, command, pktsize=64, timeout=None):
        if isinstance(command, str):
            command = command.encode('utf-8')
        if not command:
            return 0  # No zero-length USB packet on a COM stream.
        self.port.write_timeout = (self.timeout_ms if timeout is None else timeout)/1000
        total = self.port.write(bytes(command))
        if total != len(command):
            raise IOError('Incomplete Qualcomm COM write')
        return total

    def read(self, length=0x80000, timeout=None):
        # Wait for the first byte, then collect available bytes until a short
        # idle gap. Cap reads to the caller request; never consume past it.
        if length <= 0:
            return bytearray()
        limit = (self.timeout_ms if timeout is None else timeout)/1000
        deadline = time.monotonic()+limit
        self.port.timeout = limit
        first = self.port.read(1)
        if not first:
            raise TimeoutError('Qualcomm COM read timed out')
        data = bytearray(first)
        while len(data) < length:
            remaining = deadline-time.monotonic()
            if remaining <= 0:
                break
            pending = self.port.in_waiting
            self.port.timeout = min(remaining, 0.025)
            chunk = self.port.read(min(length-len(data), max(1,pending)))
            if not chunk:
                break
            data.extend(chunk)
        return data

    def close(self):
        self.port.close()
        self.connected = False


DEFAULT_USB_TIMEOUT_MS = 30000


class usb_class():
    is_serial = False

    def log(self,level,msg):
        if level>1:
            if self.debug==True:
                print(msg)
        else:
            print(msg)

    def __init__(self,vid=0x05c6, pid=0x9008, Debug=False, timeout_ms=DEFAULT_USB_TIMEOUT_MS):
        self.vid=vid
        self.pid=pid
        self.debug=Debug
        self.timeout_ms=timeout_ms
        self.connected=False

    def connect(self):
        self.device = usb.core.find(idVendor=self.vid, idProduct=self.pid)
        if self.device is None:
            self.log(2, "Couldn't detect the device. Is it connected ?")
            return False

        try:
            if self.device.is_kernel_driver_active(0):
                self.device.detach_kernel_driver(0)
        except:
            pass

        try:
            self.configuration = self.device.get_active_configuration()
        except usb.core.USBError:
            self.configuration = None
        if self.configuration is None:
            self.device.set_configuration()
            self.configuration = self.device.get_active_configuration()
        self.log(2, self.configuration)
        for itf_num in [0]:
            itf = usb.util.find_descriptor(self.configuration,
                                           bInterfaceNumber=itf_num)
            try:
                if self.device.is_kernel_driver_active(itf_num):
                    self.log(2, "Detaching kernel driver")
                    self.device.detach_kernel_driver(itf_num)
            except:
                self.log(2, "No kernel driver supported.")

            usb.util.claim_interface(self.device, itf_num)

            self.EP_OUT = usb.util.find_descriptor(itf,
                                                   # match the first OUT endpoint
                                                   custom_match= \
                                                       lambda e: \
                                                           usb.util.endpoint_direction(e.bEndpointAddress) == \
                                                           usb.util.ENDPOINT_OUT)

            self.EP_IN = usb.util.find_descriptor(itf,
                                                  # match the first OUT endpoint
                                                  custom_match= \
                                                      lambda e: \
                                                          usb.util.endpoint_direction(e.bEndpointAddress) == \
                                                          usb.util.ENDPOINT_IN)
        self.device.default_timeout = self.timeout_ms
        self.connected=True
        return True

    def write(self,command,pktsize=64,timeout=None):
        eff_timeout=self.timeout_ms if timeout is None else timeout
        pos=0
        if command==b'':
            self.device.write(self.EP_OUT, b'', eff_timeout)
        else:
            while pos<len(command):
                self.device.write(self.EP_OUT,command[pos:pos+pktsize],eff_timeout)
                pos+=pktsize

    def read(self,length=0x80000,timeout=None):
        eff_timeout=self.timeout_ms if timeout is None else timeout
        tmp=b''
        while (bytearray(tmp) == b''):
            tmp=self.device.read(self.EP_IN, length, eff_timeout)
        return bytearray(tmp)
