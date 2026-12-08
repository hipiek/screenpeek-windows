import unittest
from unittest.mock import Mock
from screen_peek_local import command, grab, read_status, TrayError, PNG

class LocalTests(unittest.TestCase):
    def test_scopes(self):
        self.assertEqual(command(),b"DISPLAY")
        self.assertEqual(command("OneNote"),b"APP OneNote")
        self.assertEqual(command("Bureau d'�tude"),"APP Bureau d'�tude".encode())
        for x in ("", " x", "x ", "x\nDISPLAY", "a"*129):
            with self.assertRaises(TrayError): command(x)
    def test_two_requests_without_prompts(self):
        io=Mock()
        io.exchange.side_effect=[b"TRAY_ON",PNG+b"display",b"TRAY_ON",PNG+b"window"]
        self.assertEqual(grab(io,"local",command()),PNG+b"display")
        self.assertEqual(grab(io,"local",command("OneNote")),PNG+b"window")
        self.assertEqual([c.args[1] for c in io.exchange.call_args_list],[b"STATUS",b"DISPLAY",b"STATUS",b"APP OneNote"])
    def test_off_locked_and_legacy(self):
        for response in (b"TRAY_OFF",b"TRAY_LOCKED",b"TRAY_ONENOTE"):
            io=Mock()
            io.exchange.return_value=response
            with self.assertRaises(TrayError): grab(io,"local",command())
            self.assertEqual([c.args[1] for c in io.exchange.call_args_list],[b"STATUS"])
    def test_no_fallback_from_invalid_window_or_revoked_permission(self):
        for response in (b"DISARMED",b"CONTEXT_OFF",b"TRAY_LOCKED"):
            io=Mock()
            io.exchange.side_effect=[b"TRAY_ON",response]
            with self.assertRaises(TrayError): grab(io,"local",command("OneNote"))
            self.assertEqual([c.args[1] for c in io.exchange.call_args_list],[b"STATUS",b"APP OneNote"])
