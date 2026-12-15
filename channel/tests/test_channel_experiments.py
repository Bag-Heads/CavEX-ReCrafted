"""Opt-in CVXT experiment regressions; no hardware or installed titles."""
import contextlib
import hashlib
import io
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import test_validate_wad as helpers
from test_validate_wad import mkbanner, pack_wad, validate_wad

CVXT = 0x0001000143565854


class ExperimentTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.chain = pack_wad.load_cert_chain(helpers.CERTCACHE, offline=True)
        cls.contents = [mkbanner.build_opening_bnr(helpers.ICON),
                        helpers.dummy_nandloader(), helpers.dummy_forwarder()]

    def test_cvxt_requires_explicit_expectation_and_own_key(self):
        wad = pack_wad.build_wad(self.contents, self.chain, title_id=CVXT)
        self.assertEqual(validate_wad.validate_wad_bytes(wad, expected_title=CVXT), [])
        codes = {c for c, _ in validate_wad.validate_wad_bytes(wad)}
        self.assertTrue({'V2.title_id', 'V3.title_id', 'V3.title_key'} <= codes)
        self.assertNotEqual(pack_wad.title_key(CVXT), pack_wad.title_key())
        self.assertEqual(pack_wad.title_key(CVXT), hashlib.sha1(b'CVXT-titlekey-v1').digest()[:16])
        old_key = pack_wad.build_wad(self.contents, self.chain, tmd_fields={'title_id': CVXT})
        self.assertIn('V3.title_key', {c for c, _ in
                      validate_wad.validate_wad_bytes(old_key, expected_title=CVXT)})

    def test_cvxt_expectation_rejects_cvxr_and_arbitrary_titles(self):
        wad = pack_wad.build_wad(self.contents, self.chain)
        self.assertIn('V2.title_id', {c for c, _ in
                      validate_wad.validate_wad_bytes(wad, expected_title=CVXT)})
        with self.assertRaises(ValueError):
            validate_wad.validate_wad_bytes(wad, expected_title=0x000000010000003A)

    def test_high_rates_keep_rate_samples_and_mono(self):
        for rate in (32000, 44100):
            with self.subTest(rate=rate), tempfile.TemporaryDirectory() as tmp:
                pcm = helpers.sine(rate, 0.05, 440.0)
                helpers.write_wav(str(Path(tmp) / 'tone.wav'), pcm, rate=rate)
                spec = helpers.ChannelWadTests().d1_with_sound(tmp, {'wav': 'tone.wav'})
                banner = mkbanner.build_opening_bnr(spec=spec)
                payload = helpers.ChannelWadTests.sound_payload(banner)
                got_rate, channels = validate_wad.decode_bns(payload)
                self.assertEqual((got_rate, len(channels), len(channels[0])), (rate, 1, len(pcm)))
                self.assertGreater(helpers.snr_db(pcm, channels[0]), 25)
                self.assertEqual(validate_wad.validate_wad_bytes(
                    pack_wad.build_wad([banner, *self.contents[1:]], self.chain)), [])

    def test_high_rate_duration_limit_and_unsupported_rate(self):
        for rate, seconds in ((32000, 20.001), (44100, 20.001), (22050, 0.01)):
            with self.subTest(rate=rate), tempfile.TemporaryDirectory() as tmp:
                wav = str(Path(tmp) / 'tone.wav')
                helpers.write_wav(wav, [0] * int(rate * seconds), rate=rate)
                with self.assertRaises(ValueError):
                    mkbanner.read_wav_pcm(wav)

    def test_sound_cap_is_explicit_and_whole_banner_cap_stays_fixed(self):
        sound = mkbanner.imd5(mkbanner.make_bns(seconds=10, rate=32000, channels=1))
        with self.assertRaises(validate_wad.Fail):
            validate_wad.check_sound_bin(sound)
        validate_wad.check_sound_bin(sound, sound_cap=len(sound) + 1)
        with self.assertRaises(validate_wad.Fail):
            validate_wad.check_sound_bin(sound, sound_cap=len(sound))
        self.assertEqual(validate_wad.SOUND_CAP, 160000)
        self.assertEqual(mkbanner.MAX_SOUND_BIN, validate_wad.SOUND_CAP)
        self.assertEqual(validate_wad.OPENING_BNR_CAP, 450000)
        with tempfile.TemporaryDirectory() as tmp:
            helpers.write_wav(str(Path(tmp) / 'tone.wav'), [0] * 320000, rate=32000)
            spec = helpers.ChannelWadTests().d1_with_sound(tmp, {'wav': 'tone.wav'})
            with self.assertRaises(ValueError):
                mkbanner.build_opening_bnr(spec=spec)
            banner = mkbanner.build_opening_bnr(spec=spec, sound_cap=200000)
            wad = pack_wad.build_wad([banner, *self.contents[1:]], self.chain, title_id=CVXT)
            self.assertEqual(validate_wad.validate_wad_bytes(wad, expected_title=CVXT, sound_cap=200000), [])
            self.assertIn('V5.sound.cap', {c for c, _ in
                          validate_wad.validate_wad_bytes(wad, expected_title=CVXT)})

    def test_cli_cvxt_pack_and_validate(self):
        with tempfile.TemporaryDirectory() as tmp:
            paths = [Path(tmp) / n for n in ('b.bnr', 'n.dol', 'f.dol')]
            for path, data in zip(paths, self.contents):
                path.write_bytes(data)
            out = str(Path(tmp) / 'CVXT.wad')
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(pack_wad.main(['--banner', str(paths[0]), '--nandloader', str(paths[1]),
                    '--forwarder', str(paths[2]), '--title', 'CVXT', '--sound-cap', '120000',
                    '--certcache', helpers.CERTCACHE, '--offline', '-o', out]), 0)
                self.assertEqual(validate_wad.main([out, '--title', 'CVXT', '--sound-cap', '120000',
                    '--scan', tmp, '--skip-sd0-gate']), 0)
                self.assertEqual(validate_wad.main([out, '--scan', tmp, '--skip-sd0-gate']), 1)

    def test_test_sound_cap_never_lifts_whole_banner_cap(self):
        oversized = self.contents[0] + b'\0' * (450001 - len(self.contents[0]))
        wad = pack_wad.build_wad([oversized, *self.contents[1:]], self.chain, title_id=CVXT)
        self.assertIn('V4.cap', {c for c, _ in validate_wad.validate_wad_bytes(
            wad, expected_title=CVXT, sound_cap=450000)})
        for cap in (0, -1, 450001):
            with self.subTest(cap=cap), self.assertRaises(ValueError):
                validate_wad.validate_wad_bytes(wad, expected_title=CVXT, sound_cap=cap)

    def test_cvxt_ticket_mismatch_still_fails(self):
        wad = pack_wad.build_wad(self.contents, self.chain, title_id=CVXT,
                                 ticket_fields={'title_id': pack_wad.TITLE_ID})
        self.assertIn('V3.title_id', {c for c, _ in
                      validate_wad.validate_wad_bytes(wad, expected_title=CVXT)})

    def test_reload_block_default_success_and_failure(self):
        # Execute the actual pre-jump block with fake libogc calls. The surrounding
        # source ordering check keeps IPC before VI shutdown and arena reduction.
        src = (Path(helpers.CHANNEL) / 'forwarder/source/main.c').read_text()
        block = src[src.index('\tfwd_release_devices();', src.index('Everything the jump needs')):
                    src.index('\n\tvoid (*entry)')]
        defaults = src[src.index('#ifndef FWD_IOS_RELOAD'):
                       src.index('extern const unsigned char cw_dol_loader_stub_start')]
        gcc = shutil.which('gcc') or 'C:/msys64/ucrt64/bin/gcc.exe'
        harness = '''#include <stdio.h>
#include <setjmp.h>
static jmp_buf escape;
static int result;
static void fwd_release_devices(void) { puts("release"); }
static int IOS_ReloadIOS(int ios) { printf("ios%d\\n", ios); return result; }
static void fwd_fail(const char *why) { puts(why); longjmp(escape, 1); }
static void vi_disable(void) { puts("vi"); }
static void SYS_SetArena2Hi(void *p) { (void)p; puts("arena"); }
int main(int argc, char **argv) {
 (void)argv; result = argc > 1 ? -1 : 0;
 void *base = 0;
 if (!setjmp(escape)) {
BLOCK
 puts("jump");
 }
 return 0;
}
'''.replace('BLOCK', block)
        harness = defaults + harness
        with tempfile.TemporaryDirectory() as tmp:
            cfile, exe = Path(tmp) / 'probe.c', Path(tmp) / 'probe.exe'
            cfile.write_text(harness)
            for flags, expected in (([], 'release\nios58\nvi\narena\njump\n'),
                                     (['-DFWD_IOS_RELOAD=58'], 'release\nios58\nvi\narena\njump\n')):
                subprocess.run([gcc, str(cfile), '-o', str(exe), *flags], check=True, capture_output=True)
                self.assertEqual(subprocess.check_output([str(exe)], text=True), expected)
                self.assertEqual(subprocess.check_output([str(exe), 'fail'], text=True),
                                 'release\nios58\nios_reload_failed\n')
            bad = subprocess.run([gcc, str(cfile), '-o', str(exe), '-DFWD_IOS_RELOAD=57'],
                                 capture_output=True)
            self.assertNotEqual(bad.returncode, 0)
            self.assertIn(b'The forwarder must reload IOS58', bad.stderr)


if __name__ == '__main__':
    unittest.main()
