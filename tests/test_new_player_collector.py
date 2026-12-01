import sys
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from new_player_evidence import NewPlayerEvidence, STEPS, requested_config
import new_player_card as card
import json
import subprocess
import shutil
from test_new_player_fixtures import FixtureToolsTest
from tempfile import TemporaryDirectory


def tape(terminal="success", power=0):
    c = NewPlayerEvidence("test")
    c.note(dict(event="npj_config", run_id="test", world="tutorial",
                play_seconds=60, cancel_at=50 if terminal == "cancelled" else -1,
                power_quit=power, jar="absent" if terminal == "no_jar_message" else "present"))
    for i, step in enumerate(STEPS + (("power_quit",) if power else ())):
        if step == "import_terminal" and terminal == "cancelled":
            c.note(dict(event="npj_cancel", run_id="test", ms=2500, percent=50))
        reason = ("no_jar_message_observed" if terminal == "no_jar_message" else "progress_screen") if step == "start_import" else terminal if step == "import_terminal" else (
            "imported_pack_and_backdrop_ready" if terminal == "success" else "active_pack_retained") if step == "apply_pack" else "ok"
        c.note(dict(event="npj", run_id="test", step=step, ok=1,
                    ms=i * 1000 + (60000 if i >= 6 else 0), reason=reason))
    c.note(dict(event="npj_diff", run_id="test", dx=0, dy=.001, dz=0,
                before=[3, 0], after=[3, 0]))
    return c


class EvidenceTest(unittest.TestCase):
    def test_open_world_request(self):
        options=["jar=absent","world=open:Fixture 7","play_seconds=60"]
        config=requested_config(options)
        self.assertEqual(config["world"],"open:Fixture 7")
        c=NewPlayerEvidence("test",options)
        c.note(dict(event="npj_config",run_id="test",**config))
        self.assertIsNone(c.error)
        c=NewPlayerEvidence("test",options)
        c.note(dict(event="npj_config",run_id="test",**dict(config,world="open:Other")))
        self.assertIn("world",c.error)
        for name in ("CavEX Tutorial","CaveWii Tutorial","cAvEx TuToRiAl"):
            with self.assertRaises(ValueError): requested_config(["jar=absent","world=open:"+name])
            self.assertEqual(requested_config(["jar=absent","world=open:"+name,"allow_tutorial=1"])["world"],"open:"+name)
        for value in ("", "../bad", "a/b", "a\\b", "sd:x", ".hidden", "bad,slot", 'bad"slot', "bad\nslot", "bad.", "bad ", "x"*96):
            with self.assertRaises(ValueError): requested_config(["jar=absent","world=open:"+value])
        self.assertEqual(requested_config(options+["world=new"])["world"],"new")
        self.assertEqual(requested_config(options+["world=tutorial"])["world"],"tutorial")

    def test_requested_options_cross_checked(self):
        import wii_telemetry_server as m
        options=["jar=present", "world=new", "play_seconds=60", "cancel_at=50",
                 "power_quit=1", "dupe_check=record", "expect_recovery=1"]
        config=dict(event="npj_config",run_id="test",**requested_config(options))
        with TemporaryDirectory() as tmp:
            for field,value in ((None,None),("jar","absent"),("world","tutorial"),
                    ("play_seconds",300),("cancel_at",-1),("power_quit",0),
                    ("dupe_check",0),("expect_recovery",0)):
                with self.subTest(field=field):
                    args=m.parse_collector_args(["--profile","new_player_journey","--run-id","test",
                        "--out",tmp,*[v for option in options for v in ("--cw-npj",option)]])
                    c=m.Collector(args)
                    c.process(dict(config,**({field:value} if field else {})))
                    if field: self.assertIsNotNone(c.new_player.error)
                    else: self.assertIsNone(c.new_player.error)
        c=NewPlayerEvidence("test",["jar=present"])
        c.note(dict(event="npj_config",run_id="test",**requested_config(["jar=present"])))
        self.assertIsNone(c.error)
        c=NewPlayerEvidence("test",["jar=present","dupe_check=painting"])
        c.note(tape().config)
        self.assertIn("dupe_check",c.error)
        for bad in (["jar=unknown"],["jar=absent","cancel_at=0"],["play_seconds=60"],
                    ["jar=present","unknown=1"],["jar=present","expect_recovery=2"]):
            with self.assertRaises(ValueError): requested_config(bad)
        self.assertEqual(requested_config(["jar=present","dupe_check=painting","dupe_check=record"])["dupe_check"],2)


    @unittest.skipUnless(shutil.which("powershell") or shutil.which("pwsh"), "PowerShell not installed")
    def test_journey_tps_census_refused_before_io(self):
        root=Path(__file__).resolve().parents[1]
        exe=shutil.which("powershell") or shutil.which("pwsh")
        for runner in ("run_wii_hardware.ps1","run_staged_wii_hardware.ps1"):
            text=(root/"tools"/runner).read_text(encoding="utf-8")
            a=text.index('$ErrorActionPreference = "Stop"')
            b=text.index(". (Join-Path $PSScriptRoot 'soak_options.ps1')",a)
            for profile,tps in (("new_player_journey",True),("new_player_journey",False),
                                ("far_walk_6m",True),("far_walk_6m",False)):
                with self.subTest(runner=runner,profile=profile,tps=tps):
                    code=(f"$Profile='{profile}'; $TpsCpu=${str(tps).lower()}; "
                          +text[a:b]+"; Write-Output 'PREFLIGHT_OK'")
                    r=subprocess.run([exe,"-NoProfile","-ExecutionPolicy","Bypass","-Command",code],
                                     capture_output=True,text=True,timeout=20)
                    # The direct runner has never provided a TPS observer;
                    # preserve its refusal for all profiles, with a useful error.
                    refused=tps and (profile=="new_player_journey" or runner=="run_wii_hardware.ps1")
                    self.assertEqual(r.returncode!=0,refused,r.stdout+r.stderr)
                    if refused:
                        message="runs without -TpsCpu" if profile=="new_player_journey" else "no TPS observer"
                        self.assertIn(message,r.stderr)
                        self.assertNotIn("PREFLIGHT_OK",r.stdout)
                    else: self.assertIn("PREFLIGHT_OK",r.stdout)

    @unittest.skipUnless(shutil.which("powershell") or shutil.which("pwsh"), "PowerShell not installed")
    def test_direct_journey_tps_actual_script_no_io(self):
        root=Path(__file__).resolve().parents[1]
        exe=shutil.which("powershell") or shutil.which("pwsh")
        with TemporaryDirectory() as tmp:
            out=Path(tmp)/"must-not-exist"
            r=subprocess.run([exe,"-NoProfile","-ExecutionPolicy","Bypass","-File",
                str(root/"tools/run_wii_hardware.ps1"),"-WiiHost","127.0.0.1",
                "-Profile","new_player_journey","-TpsCpu","-OutRoot",str(out),
                "-Python","missing-python","-WiiloadExe","missing-wiiload"],
                capture_output=True,text=True,timeout=20)
            self.assertNotEqual(r.returncode,0,r.stdout+r.stderr)
            self.assertIn("runs without -TpsCpu",r.stderr)
            self.assertFalse(out.exists(),"refuse before output dirs/card/build/collector")

    @unittest.skipUnless(shutil.which("powershell") or shutil.which("pwsh"), "PowerShell not installed")
    def test_requested_options_forwarded_by_both_runners(self):
        root=Path(__file__).resolve().parents[1]
        exe=shutil.which("powershell") or shutil.which("pwsh")
        journey="jar=present,world=open:Fixture 7,play_seconds=60,dupe_check=record,expect_recovery=1,allow_tutorial=1"
        for name,var in (("run_wii_hardware.ps1","collectorArgs"),("collect_staged_wii.ps1","args")):
            text=(root/"tools"/name).read_text()
            start=text.index("foreach($option in ($Journey -join ',').Split(','))",text.index("--expected-build"))
            block=text[start:text.index("\n}",start)+2]
            command="$Journey=@('"+journey+"'); $"+var+"=@(); "+block+"; ConvertTo-Json -Compress -InputObject $"+var
            result=subprocess.run([exe,"-NoProfile","-ExecutionPolicy","Bypass","-Command",command],
                                  capture_output=True,text=True)
            self.assertEqual(result.returncode,0,result.stderr)
            actual=json.loads(result.stdout)
            self.assertEqual(actual,[v for option in journey.split(',') for v in ("--cw-npj",option)])
        # The staged runner crosses a child PowerShell boundary with one comma-joined argument.
        text=(root/"tools/run_staged_wii_hardware.ps1").read_text()
        start=text.index('if($Journey.Count -gt 0) { $collectArgs')
        block=text[start:text.index('\n',start)]
        result=subprocess.run([exe,"-NoProfile","-ExecutionPolicy","Bypass","-Command",
            "$Journey=@('"+journey+"'); $collectArgs=@(); "+block+"; ConvertTo-Json -Compress -InputObject $collectArgs"],
            capture_output=True,text=True)
        self.assertEqual(result.returncode,0,result.stderr)
        self.assertEqual(json.loads(result.stdout),["-Journey",journey])

    @unittest.skipUnless(shutil.which("powershell") or shutil.which("pwsh"), "PowerShell not installed")
    def test_host_options_match_game_grammar(self):
        root = Path(__file__).resolve().parents[1]
        exe = shutil.which("powershell") or shutil.which("pwsh")
        # hw_run.c's world leaf/last-option-wins rules and strtol decimal grammar.
        good = [["jar=present", "world=open:NPJ_R7_remote_1105"],
                ["jar=absent", "world=open:" + "x" * 95],
                ["jar=absent", "world=open: A-_[7]!"],
                ["jar=absent", "world=open:CavEX Tutorial", "allow_tutorial=1"],
                ["jar=absent", "world=open:CaveWii Tutorial", "world=new"],
                ["jar=absent", "world=open:Fixture", "world=tutorial"],
                ["jar=absent", "jar=present", "cancel_at=0", "cancel_at=99"],
                ["jar=present", "play_seconds=+060", "cancel_at=-0"],
                ["jar=present", "play_seconds= 300", "cancel_at=0001"],
                ["jar=present", "power_quit=1", "power_quit=0", "expect_recovery=1",
                 "dupe_check=painting", "dupe_check=record", "allow_tutorial=0"]]
        bad = [["jar=present", "world=open:" + name] for name in
               ("", "../x", ".hidden", "a/b", "a\\b", "sd:x", 'a"b', "a?b", "a*b",
                "a<b", "a>b", "a|b", "bad,slot", "bad\nslot", "bad\tslot", "bad.", "bad ",
                "\u00e9", "x" * 96, "CavEX Tutorial", "cAvEwIi TuToRiAl")]
        bad += [["jar=present", opt] for opt in ("WORLD=new", "world=NEW", "world=open:x\n",
                "allow_tutorial=2", "play_seconds=59", "play_seconds=301", "play_seconds=60 ",
                "cancel_at=100", "cancel_at=-1", "power_quit=01", "jar=Present", "unknown=1")]
        bad += [["jar=present", "world=open:CavEX Tutorial", "allow_tutorial=1", "allow_tutorial=0"],
                ["jar=present", "cancel_at=0", "jar=absent"], ["world=new"]]
        cases = [dict(options=opts, ok=ok, profile="new_player_journey")
                 for ok, values in ((True, good), (False, bad)) for opts in values]
        cases.append(dict(options=["jar=present"], ok=False, profile="far_idle_2m"))
        command = (". '" + str(root / "tools/new_player_card_step.ps1").replace("'", "''") + "'; "
                   "$cases = [Console]::In.ReadToEnd() | ConvertFrom-Json; "
                   "$results = @(foreach($case in $cases) { try { "
                   "Assert-NpjJourneyOptions -Profile $case.profile -Journey $case.options; $true "
                   "} catch { $false } }); ConvertTo-Json -Compress -InputObject $results")
        result = subprocess.run([exe, "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command", command],
                                input=json.dumps(cases), capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        actual = json.loads(result.stdout)
        for case, ok in zip(cases, actual):
            with self.subTest(options=case["options"]): self.assertEqual(ok, case["ok"])
        self.assertEqual(len(actual), len(cases))

    def test_rig_numeric_witnesses_required(self):
        for dupe, recovery in ((1,0),(2,0),(0,1),(1,1)):
            good=tape()
            config=dict(good.config,dupe_check=dupe,expect_recovery=recovery)
            check=dict(event="npj_checks",run_id="test",id=0,count=0,results=1,uses=2,
                       recovery_notice=1,recovery_bytes=1)
            def make(witness):
                c=NewPlayerEvidence("test"); c.note(config)
                for e in good.steps[:6]: c.note(e)
                if witness: c.note(witness)
                c.note(dict(event="npj",run_id="test",step="rig_checks",ok=1,ms=6000))
                for e in good.steps[6:]: c.note(dict(e,ms=e["ms"]+1000))
                c.note(good.diff)
                return c
            self.assertIsNone(make(check).complete_error())
            self.assertIsNotNone(make(None).complete_error())
            fields=("id","count","results","uses") if dupe else ("recovery_notice","recovery_bytes")
            for name in fields:
                self.assertIsNotNone(make(dict(check,**{name:255})).complete_error())
            # Integration must forward npj_checks to the ordered collector.
            import wii_telemetry_server as m
            with TemporaryDirectory() as tmp:
                c=m.Collector(m._selftest_args(Path(tmp),"test","new_player_journey",duration=1830))
                expected=make(check)
                c.process(config)
                for e in expected.steps:
                    if e["step"]=="rig_checks": c.process(check)
                    c.process(e)
                c.process(good.diff)
                self.assertIsNone(c.new_player.complete_error())

    def test_import_outcomes_and_power(self):
        for terminal in ("success", "cancelled", "no_jar_message"):
            for power in (0, 1):
                self.assertIsNone(tape(terminal, power).complete_error())

    def test_fail_closed(self):
        c = NewPlayerEvidence("test")
        self.assertIsNotNone(c.complete_error())
        for field, value in (("dx", 1), ("dy", float("nan")), ("after", [0, 0])):
            c = tape(); c.diff[field] = value
            self.assertIsNotNone(c.complete_error())
        c = tape(); c.steps.pop()
        self.assertIsNotNone(c.complete_error())
        c = tape(); c.steps[6]["ms"] = c.steps[5]["ms"] + 59999
        self.assertIsNotNone(c.complete_error())
        c = tape(); c.note(dict(event="npj", run_id="test", step="reload", ok=1, ms=99999))
        self.assertIsNotNone(c.complete_error())

    def test_jar_and_cancel_rules(self):
        for value in (None, "", "unknown"):
            config = dict(tape().config)
            if value is None:
                del config["jar"]
            else:
                config["jar"] = value
            c = NewPlayerEvidence("test"); c.note(config)
            self.assertEqual(c.complete_error(), "invalid journey config")
        config = dict(tape("cancelled").config, jar="absent")
        c = NewPlayerEvidence("test"); c.note(config)
        self.assertEqual(c.complete_error(), "invalid journey config")
        for terminal in ("success", "cancelled", "no_jar_message"):
            c = tape(terminal)
            c.config["jar"] = "present" if terminal == "no_jar_message" else "absent"
            self.assertIsNotNone(c.complete_error())
        c = tape("no_jar_message"); c.steps[2]["reason"]="no_jar_import_row_absent"
        self.assertIsNotNone(c.complete_error())
        c = tape("no_jar_message"); c.config.update(jar="present", cancel_at=50)
        self.assertIsNotNone(c.complete_error())
        c = tape("cancelled"); c.cancel = None
        self.assertIsNotNone(c.complete_error())
        c = tape("cancelled"); c.cancel["ms"] = c.steps[3]["ms"]+1
        self.assertIsNotNone(c.complete_error())
        c = tape(); c.config["cancel_at"] = 50
        self.assertIsNotNone(c.complete_error())
        c = tape("cancelled"); c.config["cancel_at"] = -1
        self.assertIsNotNone(c.complete_error())
        for edit in ({"percent":49}, {"ms":1999}, {"ms":"2500"}):
            c = NewPlayerEvidence("test"); good=tape("cancelled")
            for e in [good.config, *good.steps[:3]]: c.note(e)
            c.note(dict(good.cancel, **edit))
            self.assertEqual(c.error, "invalid cancel dispatch")
        c = tape("cancelled"); c.note(c.cancel)
        self.assertEqual(c.error, "invalid cancel dispatch")

    def test_production_observer_and_completion(self):
        root = Path(__file__).resolve().parents[1]
        src = (root/"source/game/gui/screen_texturepacks.c").read_text(encoding="utf-8")
        # r20 Texture packs (lane 3, de79d4671): the no-jar line is the status
        # block's second line. Same meaning as before: the observer flag is
        # set only for the no-jar case (no jar on the card, title side), only
        # once, AFTER the text call that draws the line, and only when the
        # fitted line is not empty.
        self.assertEqual(src.count("s_no_jar_message_drawn = true"), 1)
        draw = src.index("else if(!ingame_mode && !s_import_available")
        end = src.index("/* The buttons:", draw)
        block = src[draw:end]
        self.assertIn("Put b1.7.3.jar in sd:/apps/cavex-recrafted/beta/", block)
        self.assertIn("no_jar_line = true;", block)
        self.assertIn("if(no_jar_line && lines[1][0])\n\t\t\ts_no_jar_message_drawn = true;", block.replace("\r\n", "\n"))
        self.assertLess(block.index("no_jar_line = true;"), block.index("gutil_text_rgb"))
        self.assertLess(block.index("gutil_text_rgb"), block.index("s_no_jar_message_drawn = true"))
        for fn in ("screen_texpacks_reset", "screen_texpacks_render2D"):
            self.assertIn("s_no_jar_message_drawn = false;", src[src.index("static void "+fn+"(struct screen* s, int width, int height) {"):][:180])
        src = (root/"source/main.c").read_text(encoding="utf-8")
        power = src.index("if(s_power_quit.ready) {", src.index("int main("))
        self.assertNotIn("hw_telemetry_emit_profile_done", src[power:src.index("break;", power)])
        completion = src[src.index("if(s->phase >= NPJ_DONE) {"):src.index("int main(")]
        self.assertIn("else cl_hook_profile_done", completion)
        self.assertEqual(completion.count("hw_telemetry_emit_profile_done"), 1)

    def test_collector_integrated(self):
        import wii_telemetry_server as m
        from tempfile import TemporaryDirectory
        with TemporaryDirectory() as tmp:
            c = m.Collector(m._selftest_args(Path(tmp), "test", "new_player_journey", duration=1830))
            for terminal in ("success", "cancelled", "no_jar_message"):
                c = m.Collector(m._selftest_args(Path(tmp), "test", "new_player_journey", duration=1830))
                good=tape(terminal)
                c.process(good.config)
                for i,e in enumerate(good.steps):
                    if i==3 and good.cancel: c.process(good.cancel)
                    c.process(e)
                c.process(good.diff)
                self.assertIsNone(c.new_player.complete_error())
            self.assertEqual(m.PROFILES["new_player_journey"]["scenario"], "new_player_journey")
            # A forged completion without the tape, or without explicit status,
            # must fail even after generic heartbeat/world gates are satisfied.
            for status in ("ok", None):
                c = m.Collector(m._selftest_args(Path(tmp), "test", "new_player_journey", duration=1830))
                c.hb_count = 100
                c.world_loaded_seen = True
                c.process(dict(event="profile_done", run_id="test", status=status))
                self.assertTrue(c.fail_reason)


class CardTest(unittest.TestCase):
    def test_named_fixture_restore_order(self):
        import new_player_fixtures as f
        from test_new_player_fixtures import world_fixture
        with TemporaryDirectory() as tmp:
            root=Path(tmp); mounted=root/"card"
            saves=mounted/"apps/cavex-recrafted/saves"; saves.mkdir(parents=True)
            (saves/"keeper").mkdir(); (saves/"keeper/level.dat").write_bytes(b"keeper")
            snapshot=root/"snapshot"; backup=root/"fixture-backup"
            card.snapshot(saves,snapshot,"r7")
            f.corrupt_world(mounted,backup,"r7",world_fixture(root/"world"),slot="NPJ_R7_fresh")
            (saves/"NPJ_R7_fresh/level.dat").write_bytes(b"journey checkpoint")
            tape=root/"telemetry.ndjson"
            tape.write_text(json.dumps(dict(event="npj_world",run_id="r7",new_world=0,
                directory_hex="NPJ_R7_fresh".encode().hex()))+"\n")
            with self.assertRaisesRegex(ValueError,"unowned changes retained"):
                card.restore(saves,snapshot,"r7",tape)
            self.assertTrue((saves/"NPJ_R7_fresh").exists())
            f.restore_fixture(backup,"r7")
            card.restore(saves,snapshot,"r7",tape)
            self.assertEqual(card.inventory(saves),card.inventory(snapshot/"saves"))

    def fixture(self, root):
        saves=root/"saves"; saves.mkdir()
        for name in ("CavEX Tutorial", "keeper seed 12345"):
            (saves/name).mkdir()
            (saves/name/"level.dat").write_bytes(b"original\x00\xff")
        (saves/"CavEX Tutorial"/"empty").mkdir()
        backup=root/"snapshot"
        card.snapshot(saves, backup, "test")
        tape=root/"telemetry.ndjson"
        tape.write_text(json.dumps(dict(event="npj_world", run_id="test",
            new_world=1, directory_hex="new seed 12345".encode().hex()))+"\n")
        return saves,backup,tape

    def test_restore_tutorial_remove_only_owned_world(self):
        with TemporaryDirectory() as tmp:
            saves,backup,tape=self.fixture(Path(tmp))
            (saves/"CavEX Tutorial"/"level.dat").write_bytes(b"mutated")
            (saves/"CavEX Tutorial"/"new_region").write_bytes(b"new")
            (saves/"new seed 12345").mkdir()
            (saves/"new seed 12345"/"level.dat").write_bytes(b"run world")
            card.restore(saves,backup,"test",tape)
            self.assertEqual(card.inventory(saves),card.inventory(backup/"saves"))
            self.assertTrue((saves/"keeper seed 12345").is_dir())
            self.assertFalse((saves/"new seed 12345").exists())
            self.assertEqual(json.loads((backup/"restored.json").read_text())["status"], "PASS")
            with self.assertRaises(ValueError): card.check(backup,"test")

    def test_fat_tutorial_snapshot_spelling(self):
        with TemporaryDirectory() as tmp:
            root=Path(tmp); saves=root/"saves"; saves.mkdir()
            tutorial=saves/"cavex tutorial"; tutorial.mkdir()
            (tutorial/"level.dat").write_bytes(b"original")
            backup=root/"backup"; card.snapshot(saves,backup,"case")
            (tutorial/"level.dat").write_bytes(b"mutated")
            card.restore(saves,backup,"case",root/"no-tape")
            self.assertEqual((tutorial/"level.dat").read_bytes(),b"original")

    def test_foreign_and_unwitnessed_additions_are_retained(self):
        for witness in ("different_run", "no_tape"):
            with self.subTest(witness=witness), TemporaryDirectory() as tmp:
                saves,backup,tape=self.fixture(Path(tmp))
                (saves/"new seed 12345").mkdir()
                if witness=="no_tape": tape.unlink()
                else: tape.write_text(tape.read_text().replace('"test"','"other"'))
                with self.assertRaisesRegex(ValueError,"unowned changes retained"):
                    card.restore(saves,backup,"test",tape)
                self.assertTrue((saves/"new seed 12345").exists())
                self.assertFalse((backup/"restored.json").exists())

    def test_snapshot_hash_wrong_run_and_unrelated_changes(self):
        with TemporaryDirectory() as tmp:
            saves,backup,tape=self.fixture(Path(tmp))
            with self.assertRaises(ValueError): card.check(backup,"wrong")
            with self.assertRaises(FileExistsError): card.snapshot(saves,backup,"test")
            (saves/"keeper seed 12345"/"level.dat").write_bytes(b"unrelated")
            with self.assertRaisesRegex(ValueError,"unowned changes retained"):
                card.restore(saves,backup,"test",tape)
            self.assertEqual((saves/"keeper seed 12345"/"level.dat").read_bytes(),b"unrelated")
            (backup/"saves"/"CavEX Tutorial"/"level.dat").write_bytes(b"corrupt backup")
            with self.assertRaisesRegex(ValueError,"corrupted snapshot"):
                card.restore(saves,backup,"test",tape)

    def test_unsafe_or_preexisting_world_witness_refused(self):
        for name in ("../escape", "C:/outside", "keeper seed 12345", "CavEX Tutorial"):
            with self.subTest(name=name), TemporaryDirectory() as tmp:
                saves,backup,tape=self.fixture(Path(tmp))
                tape.write_text(json.dumps(dict(event="npj_world",run_id="test",new_world=1,
                    directory_hex=name.encode().hex())))
                before=card.inventory(saves)
                with self.assertRaises(ValueError): card.restore(saves,backup,"test",tape)
                self.assertEqual(card.inventory(saves),before)

    @unittest.skipUnless(shutil.which("powershell") or shutil.which("pwsh"), "PowerShell not installed")
    def test_runner_offline_steps_and_option_validation(self):
        root=Path(__file__).resolve().parents[1]
        helper=root/"tools/new_player_card_step.ps1"
        for options,ok in (("",False),("jar=unknown",False),("jar=absent,cancel_at=0",False),
                           ("jar=present,cancel_at=0",True),("jar=absent",True),
                           ("jar=absent,dupe_check=painting",True),
                           ("jar=absent,dupe_check=record,expect_recovery=1",True),
                           ("jar=absent,dupe_check=bad",False),("jar=absent,expect_recovery=2",False)):
            code=f"$ErrorActionPreference='Stop'; . '{helper}'; Assert-NpjJourneyOptions -Profile new_player_journey -Journey '{options}'"
            r=subprocess.run([shutil.which("powershell") or shutil.which("pwsh"),"-NoProfile","-ExecutionPolicy","Bypass","-Command",code],capture_output=True,text=True)
            self.assertEqual(r.returncode==0,ok,r.stdout+r.stderr)
        for runner in ("run_wii_hardware.ps1","run_staged_wii_hardware.ps1"):
            with self.subTest(runner=runner), TemporaryDirectory() as tmp:
                base=Path(tmp); saves=base/"saves"; saves.mkdir()
                (saves/"CavEX Tutorial").mkdir()
                (saves/"CavEX Tutorial"/"level.dat").write_bytes(b"original")
                args=[shutil.which("powershell") or shutil.which("pwsh"),"-NoProfile","-ExecutionPolicy","Bypass","-File",str(root/"tools"/runner),
                      "-WiiHost","127.0.0.1","-RunId","offline","-OutRoot",str(base/"out"),
                      "-Profile","new_player_journey","-JourneySavesPath",str(saves)]
                r=subprocess.run(args+["-JourneyCardStep","snapshot"],capture_output=True,text=True)
                self.assertEqual(r.returncode,0,r.stdout+r.stderr)
                (saves/"CavEX Tutorial"/"level.dat").write_bytes(b"changed")
                r=subprocess.run(args+["-JourneyCardStep","restore"],capture_output=True,text=True)
                self.assertEqual(r.returncode,0,r.stdout+r.stderr)
                self.assertEqual((saves/"CavEX Tutorial"/"level.dat").read_bytes(),b"original")


if __name__ == "__main__":
    unittest.main()
