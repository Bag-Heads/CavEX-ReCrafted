"""T9 ordered journey tape. A profile_done claim alone cannot certify it."""
import math

STEPS = ("boot_title", "open_texture_packs", "start_import", "import_terminal",
         "apply_pack", "open_world", "play", "save_quit", "reload")


def valid_open_world(value):
    name = value[5:] if isinstance(value, str) and value.startswith("open:") else ""
    return (0 < len(name) < 96 and not name.startswith(".") and name[-1] not in ". "
            and all(32 <= ord(c) <= 126 and c not in '/\\:*?"<>|,' for c in name))


def requested_config(options):
    """Normalize hw_run defaults and its last-option-wins rules."""
    config = dict(world="tutorial", play_seconds=300, cancel_at=-1, power_quit=0,
                  dupe_check=0, expect_recovery=0)
    for option in options:
        key, sep, value = option.partition("=")
        if not sep:
            raise ValueError("invalid --cw-npj option: " + option)
        if key == "world" and valid_open_world(value):
            config[key] = value
        elif key in ("jar", "world", "dupe_check"):
            choices = {"jar": {"present": "present", "absent": "absent"},
                       "world": {"tutorial": "tutorial", "new": "new"},
                       "dupe_check": {"painting": 1, "record": 2}}[key]
            if value not in choices:
                raise ValueError("invalid --cw-npj option: " + option)
            config[key] = choices[value]
        elif key in ("play_seconds", "cancel_at", "power_quit", "expect_recovery", "allow_tutorial"):
            limits = {"play_seconds": (60, 300), "cancel_at": (0, 99),
                      "power_quit": (0, 1), "expect_recovery": (0, 1), "allow_tutorial": (0, 1)}[key]
            if not value.isascii() or not value.isdecimal() or not limits[0] <= int(value) <= limits[1]:
                raise ValueError("invalid --cw-npj option: " + option)
            config[key] = int(value)
        else:
            raise ValueError("invalid --cw-npj option: " + option)
    if "jar" not in config or (config["cancel_at"] >= 0 and config["jar"] != "present"):
        raise ValueError("--cw-npj requires jar=present|absent; cancel_at requires jar=present")
    if (config["world"].startswith("open:") and config["world"][5:].lower() in
            ("cavex tutorial", "cavewii tutorial") and not config.get("allow_tutorial", 0)):
        raise ValueError("journey Tutorial directory requires allow_tutorial=1")
    return config


class NewPlayerEvidence:
    def __init__(self, run_id, requested=None):
        self.run_id = run_id
        self.requested = requested_config(requested) if requested else None
        self.config = None
        self.steps = []
        self.diff = None
        self.error = None
        self.cancel = None
        self.checks = None

    def expected_steps(self):
        checks = self.config and (self.config.get("dupe_check", 0) or self.config.get("expect_recovery", 0))
        return STEPS[:6] + (("rig_checks",) if checks else ()) + STEPS[6:] + (("power_quit",) if self.config and self.config["power_quit"] else ())

    def note(self, event):
        if event.get("run_id") != self.run_id or self.error:
            return
        kind = event.get("event")
        if kind == "npj_config":
            if self.config is not None or self.steps:
                self.error = "duplicate/late journey config"
            elif ((event.get("world") not in ("tutorial", "new") and not valid_open_world(event.get("world")))
                  or event.get("allow_tutorial", 0) not in (0, 1)
                  or (valid_open_world(event.get("world")) and event["world"][5:].lower() in
                      ("cavex tutorial", "cavewii tutorial") and not event.get("allow_tutorial", 0))
                  or event.get("jar") not in ("present", "absent")
                  or type(event.get("play_seconds")) is not int
                  or not 60 <= event["play_seconds"] <= 300
                  or type(event.get("cancel_at")) is not int
                  or not -1 <= event["cancel_at"] <= 99
                  or event.get("power_quit") not in (0, 1)
                  or event.get("dupe_check", 0) not in (0, 1, 2)
                  or event.get("expect_recovery", 0) not in (0, 1)
                  or (event["cancel_at"] >= 0 and event["jar"] != "present")):
                self.error = "invalid journey config"
            else:
                self.config = event
                if self.requested:
                    mismatch = [k for k, v in self.requested.items() if event.get(k) != v]
                    if mismatch:
                        self.error = "journey config differs from requested options: " + ", ".join(mismatch)
        elif kind == "npj_cancel":
            if (not self.config or self.config["jar"] != "present"
                    or self.config["cancel_at"] < 0 or self.cancel is not None
                    or len(self.steps) != 3
                    or type(event.get("ms")) is not int
                    or event["ms"] < self.steps[-1]["ms"]
                    or type(event.get("percent")) is not int
                    or not self.config["cancel_at"] <= event["percent"] <= 100):
                self.error = "invalid cancel dispatch"
            else:
                self.cancel = event
        elif kind == "npj_diff":
            self.diff = event
        elif kind == "npj_checks":
            if not self.config or self.checks is not None or len(self.steps) != 6:
                self.error = "duplicate/late/missing-config rig checks"
            else:
                self.checks = event
        elif kind == "npj":
            expected = self.expected_steps()
            if not self.config or len(self.steps) >= len(expected) or event.get("step") != expected[len(self.steps)]:
                self.error = "missing, duplicate or out-of-order journey step"
            elif event.get("ok") != 1:
                self.error = str(event.get("reason") or "journey step failed")
            elif type(event.get("ms")) is not int or event["ms"] < 0 or (self.steps and event["ms"] < self.steps[-1]["ms"]):
                self.error = "invalid journey clock"
            else:
                self.steps.append(event)

    def complete_error(self):
        if self.error:
            return self.error
        if not self.config:
            return "missing journey config"
        expected = len(self.expected_steps())
        if len(self.steps) != expected:
            return "missing journey steps"
        terminal = self.steps[3].get("reason")
        if terminal not in ("success", "cancelled", "no_jar_message"):
            return "unrecognized importer terminal state"
        start = self.steps[2].get("reason")
        if self.config["jar"] == "absent":
            if terminal != "no_jar_message" or start != "no_jar_message_observed":
                return "expected rendered no-jar message"
        elif terminal == "no_jar_message" or start != "progress_screen":
            return "required jar import not observed"
        if terminal == "cancelled" and self.config["cancel_at"] < 0:
            return "unrequested cancellation"
        if terminal == "success" and self.config["cancel_at"] >= 0:
            return "requested cancellation never observed"
        if self.config["cancel_at"] >= 0 and (
                terminal != "cancelled" or self.cancel is None
                or self.cancel["ms"] > self.steps[3]["ms"]):
            return "cancel dispatch and cancelled terminal required"
        applied = self.steps[4].get("reason")
        if applied != ("imported_pack_and_backdrop_ready" if terminal == "success" else "active_pack_retained"):
            return "incorrect pack outcome"
        by_step = {e["step"]: e for e in self.steps}
        start = by_step.get("rig_checks", by_step["open_world"])
        if by_step["play"]["ms"] - start["ms"] < self.config["play_seconds"] * 1000:
            return "play window too short"
        if "rig_checks" in by_step:
            c = self.checks
            if not c:
                return "missing numeric rig checks"
            if self.config.get("dupe_check") and any(type(c.get(k)) is not int or c[k] != v
                    for k, v in (("id", 0), ("count", 0), ("results", 1), ("uses", 2))):
                return "dupe check failed"
            if self.config.get("expect_recovery") and any(c.get(k) != 1
                    for k in ("recovery_notice", "recovery_bytes")):
                return "recovery notice/bytes missing"
        d = self.diff
        if not d:
            return "missing reload diff"
        try:
            if any(not math.isfinite(float(d[k])) or abs(float(d[k])) > .05 for k in ("dx", "dy", "dz")):
                return "player position changed"
            if (not isinstance(d["before"], list) or len(d["before"]) != 2
                    or d["before"] != d["after"] or d["before"][0] <= 0):
                return "placed block changed"
        except (KeyError, TypeError, ValueError):
            return "invalid reload diff"
        return None
