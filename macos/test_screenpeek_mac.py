import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
import screenpeek_mac as s

class PreviewTests(unittest.TestCase):
    def test_tools(self):
        result=s.dispatch({"id":1,"method":"tools/list"})
        self.assertEqual({t["name"] for t in result["result"]["tools"]},{"screen_peek_capture","screen_peek_status"})
    def test_default_off(self):
        with tempfile.TemporaryDirectory() as d, patch.object(s,"MARKER",Path(d)/"off"):
            self.assertEqual(s.status(),"SHARING_OFF")
            with self.assertRaises(RuntimeError): s.capture()
    def test_named_never_falls_back(self):
        with patch.object(s,"status",return_value="PERMISSION_GRANTED"),patch.object(s,"run",side_effect=RuntimeError("ambiguous")) as run:
            with self.assertRaises(RuntimeError): s.capture("Notes")
            self.assertEqual(run.call_count,1)
    def test_scope_routes(self):
        fixtures=((None,("-D","1")),("Notes",("-l","55")))
        for window, expected in fixtures:
            seen=[]
            def process(*cmd):
                if cmd[1]=="window": return "55"
                if cmd[0]=="/usr/sbin/screencapture":
                    seen.append(cmd[-3:-1])
                    Path(cmd[-1]).write_bytes(s.PNG+b"synthetic bytes"*6)
                return ""
            with patch.object(s,"status",return_value="PERMISSION_GRANTED"),patch.object(s,"enabled",return_value=True),patch.object(s,"run",side_effect=process):
                self.assertTrue(s.capture(window).startswith(s.PNG))
                self.assertEqual(seen,[expected])
if __name__=="__main__":
    unittest.main()
