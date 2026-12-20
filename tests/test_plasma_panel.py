import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
import plasma_panel as plasma


class PanelTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        files = patch.multiple(plasma, CONFIG=root, BACKUPS=root / "backup",
                               ACTIVE=root / "backup/active-panels.json")
        files.start()
        self.addCleanup(files.stop)
        self.task = dict(id=4, location="bottom", screen=0, settings={"height": 46},
                         widgets=["org.kde.plasma.icontasks"])
        self.layout = dict(location="bottom", applets=[dict(plugin=self.task["widgets"][0])])

    @patch.object(plasma, "evaluate")
    def test_only_bottom_task_panels(self, evaluate):
        evaluate.return_value = [self.task, dict(self.task, id=6, location="top"),
                                 dict(self.task, id=9, widgets=["org.kde.plasma.digitalclock"])]
        self.assertEqual(plasma.task_panels(), [self.task])

    @patch.object(plasma, "evaluate")
    def test_launcher_and_edge_trigger_without_task_manager(self, evaluate):
        launcher = dict(self.task, id=1, widgets=["org.kde.plasma.kickoff"])
        strip = dict(self.task, id=2, widgets=[], settings={"hiding": "autohide"})
        evaluate.return_value = [launcher, strip, dict(strip, id=3, location="left")]
        self.assertEqual(plasma.task_panels(), [launcher, strip])

    @patch.object(plasma, "wait_for_dock")
    @patch.object(plasma, "evaluate")
    def test_upgrade_preserves_two_backups_on_one_screen(self, evaluate, wait):
        plasma.BACKUPS.mkdir()
        original = dict(self.task, layout=self.layout)
        launcher = dict(self.task, id=8, widgets=["org.kde.plasma.kickoff"])
        new_panel = dict(launcher, layout={"location": "bottom", "applets": [{"plugin": launcher["widgets"][0]}]})
        plasma.ACTIVE.write_text(json.dumps([original]))
        (plasma.BACKUPS / "panels.json").write_text(json.dumps([new_panel]))
        evaluate.side_effect = [[launcher], True, []]
        plasma.replace(plasma.BACKUPS)
        self.assertEqual(json.loads(plasma.ACTIVE.read_text()), [original, new_panel])
        evaluate.side_effect = [[self.task], [self.task], 1, [self.task, launcher]]
        plasma.restore()
        self.assertFalse(plasma.ACTIVE.exists())

    @patch.object(plasma.time, "monotonic", side_effect=[0, 13])
    def test_stale_saved_panel_is_an_error(self, clock):
        (plasma.CONFIG / "plasma-org.kde.plasma.desktop-appletsrc").write_text(
            "[Containments][4]\nplugin=org.kde.panel\n")
        with self.assertRaisesRegex(RuntimeError, "persist"):
            plasma.verify_removed({4})

    @patch.object(plasma, "wait_for_dock")
    @patch.object(plasma, "evaluate")
    def test_panel_appearing_during_startup_is_not_silently_skipped(self, evaluate, wait):
        evaluate.return_value = [self.task]
        with self.assertRaisesRegex(RuntimeError, "startup"):
            plasma.replace("")

    @patch.object(plasma, "call")
    @patch.object(plasma, "evaluate")
    def test_incomplete_export_keeps_panel(self, evaluate, call):
        evaluate.return_value = [self.task]
        call.return_value = b'var layout = {"panels":[]};'
        with self.assertRaises(RuntimeError):
            plasma.prepare()
        evaluate.assert_called_once()
        self.assertFalse(plasma.ACTIVE.exists())

    @patch.object(plasma, "wait_for_dock")
    @patch.object(plasma, "evaluate")
    def test_failure_and_reinstall(self, evaluate, wait):
        plasma.BACKUPS.mkdir()
        original = json.dumps([dict(self.task, layout=self.layout)])
        (plasma.BACKUPS / "panels.json").write_text(original)
        wait.side_effect = RuntimeError("no dock")
        with self.assertRaises(RuntimeError):
            plasma.replace(plasma.BACKUPS)
        evaluate.assert_not_called()
        self.assertFalse(plasma.ACTIVE.exists())

        wait.side_effect = None
        evaluate.side_effect = [[self.task], True, [], []]
        plasma.replace(plasma.BACKUPS)
        plasma.replace("")
        self.assertEqual(json.loads(plasma.ACTIVE.read_text()), json.loads(original))

    @patch.object(plasma, "evaluate")
    def test_restore_does_not_duplicate_a_recreated_panel(self, evaluate):
        plasma.BACKUPS.mkdir()
        plasma.ACTIVE.write_text(json.dumps([dict(self.task, layout=self.layout)]))
        evaluate.return_value = [dict(self.task, id=10)]
        plasma.restore()
        evaluate.assert_called_once()
        self.assertFalse(plasma.ACTIVE.exists())


if __name__ == "__main__":
    unittest.main()
