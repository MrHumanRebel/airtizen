#!/usr/bin/env python3
"""Chromium smoke tests of the ES5 TV UI and its real HTTP bridge."""
import base64
import functools
import http.server
import threading
import json
import math
import re
import shutil
from pathlib import Path
import subprocess
import tempfile
import time
import unittest
import urllib.request
from browser_support import launch_browser
from playwright.sync_api import sync_playwright, expect

ROOT = Path(__file__).resolve().parents[1]
SHOTS = tempfile.gettempdir()+'/'

class GUI(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.log = tempfile.TemporaryFile()
        cls.runtime = subprocess.Popen([str(ROOT/'native/build/airtizen_runtime')],stdout=cls.log,stderr=cls.log)
        for _ in range(50):
            if cls.runtime.poll() is not None:
                raise RuntimeError('Test receiver failed to start; check occupied ports')
            try:
                urllib.request.urlopen('http://127.0.0.1:45110/status',timeout=1).close()
                break
            except OSError:
                time.sleep(.1)
        else:
            cls.runtime.terminate();cls.runtime.wait(timeout=5)
            raise RuntimeError('Receiver did not start')
        cls.server = http.server.ThreadingHTTPServer(('127.0.0.1',0),functools.partial(http.server.SimpleHTTPRequestHandler,directory=str(ROOT/'app')))
        cls.server_thread = threading.Thread(target=cls.server.serve_forever,daemon=True)
        cls.server_thread.start()
        cls.playwright = sync_playwright().start()
        cls.browser = launch_browser(cls.playwright)

    @classmethod
    def tearDownClass(cls):
        cls.browser.close();cls.playwright.stop();cls.server.shutdown();cls.server.server_close()
        cls.runtime.terminate();cls.runtime.wait(timeout=5);cls.log.close()

    def setUp(self):
        self.context = self.browser.new_context(viewport={'width':1920,'height':1080})
        self.page = self.context.new_page()
        self.errors=[]
        self.page.on('pageerror', lambda error: self.errors.append(str(error)))
        self.page.set_content('<style>body{margin:0}</style><iframe name="tv" sandbox="allow-scripts" style="width:1920px;height:1080px;border:0" src="http://127.0.0.1:'+str(self.server.server_port)+'/index.html"></iframe>')
        self.ui=self.page.frame(name='tv')
        self.ui.get_by_role('heading',name='Receiver test mode').wait_for()

    def tearDown(self):
        # Route handlers still in flight must not fail on the closed page.
        for page in self.context.pages: page.unroute_all(behavior='ignoreErrors')
        self.context.unroute_all(behavior='ignoreErrors')
        self.assertEqual(self.errors,[])
        self.context.close()

    def settle(self):
        self.ui.evaluate("document.activeElement && document.activeElement.blur && document.activeElement.blur()")
        self.ui.wait_for_timeout(350)  # the focus zoom and panel entrance last at most .32 s

    def open_panel(self, nav):
        if self.ui.locator('#sidebar').get_attribute('aria-hidden')=='true':
            self.ui.locator('#menu-button').click()
        self.ui.locator(nav).click()

    def test_bitstream_stream_feeds_media_player(self):
        """Dolby Digital: the page appends the init segment, then fragments from
        half a second behind the live edge, and restarts on a new generation."""
        state = {'available': True, 'generation': 3, 'start': 1, 'latest': 5, 'codec': 'ac3'}; variants = []
        def serve(route):
            path = route.request.url.split('45110', 1)[1]
            headers = {'Access-Control-Allow-Origin': '*', 'Access-Control-Expose-Headers': 'X-AirTizen-Generation', 'X-AirTizen-Generation': str(state['generation'])}
            if path.startswith('/audio/variant/'):  # the receiver repacks: a new generation in that packing
                variants.append(path[-1]); state.update(codec={'0':'ac3','1':'ac3-mp4a','2':'eac3'}[path[-1]], generation=state['generation']+1, start=1, latest=1)
                route.fulfill(status=200, headers=headers, content_type='application/json', body='{"ok":true}')
            elif path == '/audio/state': route.fulfill(status=200, headers=headers, content_type='application/json', body=json.dumps(state))
            elif path == '/audio/init/%d' % state['generation']: route.fulfill(status=200, headers=headers, body='INIT%d' % state['generation'])
            elif path.startswith('/audio/segment/%d/' % state['generation']) and int(path.rsplit('/', 1)[1]) <= state['latest']: route.fulfill(status=200, headers=headers, body='SEG' + path.rsplit('/', 1)[1])
            else: route.fulfill(status=404, headers=headers, body='{}')
        self.context.route(re.compile(r'http://127\.0\.0\.1:45110/audio/.*'), serve)
        self.ui.evaluate("""() => {
            window.AirTizenAudioStream.stop(); window.appended = [];
            function SB() { this.updating = false; this.on = {}; }
            SB.prototype.addEventListener = function (t, f) { this.on[t] = f; };
            SB.prototype.appendBuffer = function (d) { var s = this; appended.push(String.fromCharCode.apply(null, new Uint8Array(d)));
                s.updating = true; setTimeout(function () { s.updating = false; s.on.updateend(); }, 5); };
            /* Like Chromium 47: the source opens only once the element loads it. */
            function MS() { window.lastSource = this; this.on = {}; }
            MS.prototype.addEventListener = function (t, f) { this.on[t] = f; };
            MS.prototype.addSourceBuffer = function (t) { appended.push(t); return new SB(); };
            MS.isTypeSupported = function (t) { return t === 'audio/mp4; codecs="ac-3"'; };
            var real = document.getElementById('bitstream-audio'), fake = document.createElement('div');
            real.removeAttribute('id'); fake.id = 'bitstream-audio'; document.body.appendChild(fake);
            fake.buffered = { length: 0 }; fake.currentTime = 0; fake.paused = true; fake.readyState = 0;
            fake.play = fake.pause = function () {};
            fake.load = function () { var m = window.lastSource; if (m) setTimeout(function () { if (m.on.sourceopen) m.on.sourceopen(); }, 5); };
            window.MediaSource = MS; URL.createObjectURL = function () { return 'about:blank'; }; URL.revokeObjectURL = function () {};
            window.AirTizenAudioStream.start(); }""")
        appended = lambda: self.ui.evaluate('appended.join(",")')
        for _ in range(50):
            if appended().endswith('SEG5'): break
            time.sleep(.1)
        self.assertEqual(appended(), 'audio/mp4; codecs="ac-3",INIT3,SEG4,SEG5')
        state['latest'] = 6
        for _ in range(50):
            if appended().endswith('SEG6'): break
            time.sleep(.1)
        state.update(generation=4, start=1, latest=2)
        for _ in range(50):
            if appended().endswith('INIT4,SEG1,SEG2'): break
            time.sleep(.1)
        self.assertEqual(appended(), 'audio/mp4; codecs="ac-3",INIT3,SEG4,SEG5,SEG6,audio/mp4; codecs="ac-3",INIT4,SEG1,SEG2')
        self.assertEqual(self.ui.evaluate('AirTizenAudioStream.supported("dts")'), '')
        # A TV that plays only E-AC-3: the page asks for that packing and plays the new stream.
        self.ui.evaluate("""() => { MediaSource.isTypeSupported = function (t) { return t === 'audio/mp4; codecs="ec-3"'; }; appended.length = 0; }""")
        state.update(generation=5, start=1, latest=1)
        for _ in range(60):
            if appended().endswith('INIT6,SEG1'): break
            time.sleep(.1)
        self.assertEqual((variants, appended()), (['2'], 'audio/mp4; codecs="ec-3",INIT6,SEG1'))
        self.ui.evaluate('AirTizenAudioStream.stop()')

    def test_audio_codec_needs_second_ok(self):
        status = lambda: json.load(urllib.request.urlopen('http://127.0.0.1:45110/status'))['audio']['output']
        self.open_panel('#nav-codec')
        expect(self.ui.locator('#channels-41')).to_be_disabled()
        self.ui.locator('#codec-dts').click()
        expect(self.ui.locator('#codec-dts')).to_have_text('Decoder connected? Press OK again')
        expect(self.ui.locator('#codec-pcm')).to_have_attribute('aria-pressed', 'true')
        self.ui.locator('#codec-dts').click()
        expect(self.ui.locator('#codec-dts')).to_have_attribute('aria-pressed', 'true')
        expect(self.ui.locator('#codec-state')).to_contain_text('Output: DTS 2.1 (music only)')
        self.ui.locator('#channels-41').click()
        expect(self.ui.locator('#codec-state')).to_contain_text('Output: DTS 4.1 (music only)')
        for _ in range(30):
            if status() == 'dts-4.1': break
            time.sleep(.1)
        self.assertEqual(status(), 'dts-4.1')
        audio = lambda: json.load(urllib.request.urlopen('http://127.0.0.1:45110/status'))['audio']
        self.ui.locator('#delay-up').click()
        expect(self.ui.locator('#delay-value')).to_have_text('Rear delay: 13.0 ms · 4.46 m')
        self.ui.locator('#delay-unit').click()
        self.ui.locator('#delay-up').click()  # 4.46 m -> 4.6 m
        expect(self.ui.locator('#delay-value')).to_have_text('Rear delay: 4.60 m · 13.4 ms')
        for _ in range(3): self.ui.locator('#crossover-down').click()
        expect(self.ui.locator('#crossover-value')).to_have_text('Crossover: 90 Hz')
        for _ in range(30):
            if (audio()['rearDelayUs'], audio()['crossoverHz']) == (13411, 90): break
            time.sleep(.1)
        self.assertEqual((audio()['rearDelayUs'], audio()['crossoverHz']), (13411, 90))
        # Crossover 60-120 Hz; the button stays usable at the end, so the TV remote keeps its place.
        for _ in range(5): self.ui.locator('#crossover-down').click()
        expect(self.ui.locator('#crossover-value')).to_have_text('Crossover: 60 Hz')
        expect(self.ui.locator('#crossover-down')).to_be_enabled()
        for _ in range(8): self.ui.locator('#crossover-up').click()
        expect(self.ui.locator('#crossover-value')).to_have_text('Crossover: 120 Hz')
        # Speaker levels: 0.5 dB steps, -12 to +6 dB, each pair on its own.
        self.ui.locator('#front-level-down').click()
        expect(self.ui.locator('#front-level-value')).to_have_text('Front level: −0.5 dB')
        for _ in range(3): self.ui.locator('#rear-level-up').click()
        expect(self.ui.locator('#rear-level-value')).to_have_text('Rear level: +1.5 dB')
        expect(self.ui.locator('#slope-24')).to_have_attribute('aria-pressed', 'true')
        self.ui.locator('#slope-48').click()
        expect(self.ui.locator('#slope-48')).to_have_attribute('aria-pressed', 'true')
        for _ in range(13): self.ui.locator('#sub-level-up').click()
        expect(self.ui.locator('#sub-level-value')).to_have_text('Sub level: +6.0 dB')
        for _ in range(30):
            if audio()['levels'] == [-5, 15, 60] and audio()['crossoverSlope'] == 48: break
            time.sleep(.1)
        self.assertEqual((audio()['levels'], audio()['crossoverHz'], audio()['crossoverSlope']), ([-5, 15, 60], 120, 48))
        # Time alignment: fronts and sub delayed, the rears counted from the fronts, polarity per rear and sub.
        self.ui.locator('#delay-unit').click()
        expect(self.ui.locator('#delay-unit')).to_have_text('Step: 0.1 ms')
        for _ in range(30): self.ui.locator('#front-up').click()
        expect(self.ui.locator('#front-value')).to_have_text('Front delay: 3.0 ms · 1.03 m')
        expect(self.ui.locator('#delay-value')).to_have_text('Rear delay: 13.4 ms · 4.60 m (16.4 ms in all)')
        self.ui.locator('#sub-up').click()
        expect(self.ui.locator('#sub-value')).to_have_text('Sub delay: 0.1 ms · 0.03 m')
        self.ui.locator('#rear-polarity').click(); self.ui.locator('#sub-polarity').click()
        expect(self.ui.locator('#rear-polarity')).to_have_attribute('aria-pressed', 'true')
        expect(self.ui.locator('#sub-polarity')).to_have_text('Sub polarity: Inverted')
        want = (3000, 100, True, True)
        for _ in range(30):
            a = audio()
            if (a['frontDelayUs'], a['subDelayUs'], a['rearInverted'], a['subInverted']) == want: break
            time.sleep(.1)
        self.assertEqual((a['frontDelayUs'], a['subDelayUs'], a['rearInverted'], a['subInverted']), want)
        # Test signals: one speaker or several together, through the receiver.
        test = lambda: audio()['test']
        self.ui.locator('#test-pink').click()
        expect(self.ui.locator('#test-pink')).to_have_attribute('aria-pressed', 'true')
        expect(self.ui.locator('#test-hz-up')).to_be_disabled()  # the frequency is for the sine
        for _ in range(30):
            if test() == {'signal': 'pink', 'hz': 100, 'channels': 3}: break
            time.sleep(.1)
        self.assertEqual(test(), {'signal': 'pink', 'hz': 100, 'channels': 3})
        self.ui.locator('#test-fr').click(); self.ui.locator('#test-sub').click()  # front left and sub: phase by ear
        self.ui.locator('#test-sine').click(); self.ui.locator('#test-hz-down').click()
        expect(self.ui.locator('#test-hz-value')).to_have_text('Frequency: 80 Hz')
        for _ in range(30):
            if test() == {'signal': 'sine', 'hz': 80, 'channels': 5}: break
            time.sleep(.1)
        self.assertEqual(test(), {'signal': 'sine', 'hz': 80, 'channels': 5})
        self.ui.locator('#test-all').click()
        expect(self.ui.locator('#test-rr')).to_have_attribute('aria-pressed', 'true')
        for _ in range(30):
            if test()['channels'] == 31: break
            time.sleep(.1)
        self.assertEqual(test()['channels'], 31)
        self.ui.locator('#channels-21').click()  # 2.1: the rears' settings are off, front and sub stay
        expect(self.ui.locator('#test-rl')).to_be_disabled()
        for _ in range(30):
            if test()['channels'] == 7: break
            time.sleep(.1)
        self.assertEqual(test()['channels'], 7)
        expect(self.ui.locator('#rear-polarity')).to_be_disabled(); expect(self.ui.locator('#sub-polarity')).to_be_enabled()
        self.ui.locator('#channels-41').click()
        for el in self.ui.locator('#codec-panel button:visible').all():
            box = el.bounding_box(); self.assertLessEqual(box['y'] + box['height'], 1080)
        self.ui.locator('#codec-pcm').click()
        expect(self.ui.locator('#channels-41')).to_be_disabled()
        expect(self.ui.locator('#test-sub')).to_be_disabled(); expect(self.ui.locator('#test-fl')).to_have_text('Left')
        self.page.keyboard.press('Escape'); self.page.keyboard.press('Escape')  # closing the menu stops it
        for _ in range(30):
            if test()['signal'] == 'off': break
            time.sleep(.1)
        self.assertEqual(test()['signal'], 'off')
        self.open_panel('#nav-codec')
        for _ in range(30):
            if status() == 'pcm': break
            time.sleep(.1)
        self.assertEqual(status(), 'pcm')

    def test_phone_remote_pairs_and_presses_tv_controls(self):
        """Phone remote: the TV shows a QR code; the phone page it opens drives the TV's own controls."""
        tokens=[]
        self.page.on('request',lambda r: tokens.append(r.url.rsplit('/',1)[1]) if '/phone/token/' in r.url else None)
        # The packaged TV app reads its own remote.html; the sandboxed test frame needs CORS for it.
        page=(ROOT/'app/remote.html').read_text()
        self.page.route('**/remote.html',lambda route: route.fulfill(status=200,content_type='text/html',headers={'Access-Control-Allow-Origin':'*'},body=page))
        self.open_panel('#nav-phone')
        expect(self.ui.locator('#phone-toggle')).to_have_text('Phone remote: Off')
        self.ui.locator('#phone-toggle').click()
        expect(self.ui.locator('#phone-toggle')).to_have_text('Phone remote: On')
        expect(self.ui.locator('#phone-url')).to_contain_text(':45111/phone')
        self.assertEqual(self.ui.evaluate("getComputedStyle(document.getElementById('phone-qr')).visibility"),'visible')
        token=[t for t in tokens if t!='0'][-1]
        self.assertRegex(token,'^[0-9a-f]{32}$')
        self.assertNotIn(token,self.ui.locator('#phone-panel').inner_text())  # only in the QR code
        expect(self.ui.locator('#phone-login')).to_be_visible()
        expect(self.ui.locator('#phone-code')).to_have_text(re.compile(r'^\d{3} \d{3}$'))
        for selector in ('#phone-qr','#phone-toggle','#phone-new'):
            box=self.ui.locator(selector).bounding_box(); self.assertLessEqual(box['y']+box['height'],1080,selector)
        self.page.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/phone-panel.png')
        # HTTPS with the TV's own CA, which this browser does not trust (the phone installs it).
        phone=self.browser.new_context(ignore_https_errors=True,viewport={'width':390,'height':844}).new_page()
        phone.goto('https://127.0.0.1:45111/phone#'+token)
        expect(phone.locator('#tv')).to_have_class(re.compile(r'\blive\b'))
        self.assertNotIn(token,phone.url)  # the fragment is dropped from the address bar
        expect(self.ui.locator('#phone-ca')).to_contain_text(':45111/ca.crt')
        expect(phone.locator('#trust')).to_be_visible()
        self.assertEqual(phone.locator('#trust-link').get_attribute('href'),'http://127.0.0.1:45111/ca.crt')
        phone.locator('#trust-close').click(); expect(phone.locator('#trust')).to_be_hidden()
        self.assertEqual(phone.evaluate("[].filter.call(document.querySelectorAll('*'), e => /blur/.test(getComputedStyle(e).filter+getComputedStyle(e).backdropFilter)).length"),0)
        phone.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/phone.png')
        phone.locator('#tile-eq-panel').click()
        switch=phone.locator('#controls .row[aria-label^="EQ:"]')
        expect(switch).to_have_attribute('aria-pressed','false')
        switch.click()
        expect(self.ui.locator('#eq-toggle')).to_have_text('EQ: On')
        expect(phone.locator('#controls .row[aria-label="EQ: On"]')).to_have_attribute('aria-pressed','true')
        # Graphic EQ: a tap only picks a band; a vertical slide sets it; −/+ step 0.5 dB.
        graph=phone.locator('#geq').bounding_box()
        x0=graph['x']+graph['width']*0.5/32; mid=graph['y']+graph['height']*0.5
        phone.mouse.click(x0,graph['y']+2)
        expect(phone.locator('#geq-band')).to_have_text('20 Hz'); expect(phone.locator('#geq-gain')).to_have_text('0.0 dB')
        phone.mouse.move(x0,mid); phone.mouse.down(); phone.mouse.move(x0,mid-graph['height'],steps=8); phone.mouse.up()
        expect(phone.locator('#geq-gain')).to_have_text('+12.0 dB')
        phone.mouse.click(graph['x']+graph['width']*5.5/32,mid)
        expect(phone.locator('#geq-band')).not_to_have_text('20 Hz')
        for _ in range(12): phone.locator('#geq-minus').click()
        expect(phone.locator('#geq-gain')).to_have_text('-6.0 dB')
        phone.locator('#geq-prev').click(); phone.locator('#geq-plus').click()
        for _ in range(40):
            gains=self.ui.evaluate('AirTizenEq.state().gains.slice(0,6)')
            if gains==[120,0,0,0,5,-60]: break
            time.sleep(.1)
        self.assertEqual(gains,[120,0,0,0,5,-60])
        self.assertEqual(phone.evaluate('document.documentElement.scrollWidth'),390)  # nothing wider than the phone
        expect(phone.locator('#geq-band')).to_contain_text('Hz')
        phone.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/phone-eq.png')
        # Parametric: the phone shows the TV's point editor in place of the graphic bands.
        phone.locator('#controls .row[aria-label="Mode: Graphic"]').click()
        expect(self.ui.locator('#eq-mode')).to_have_text('Mode: Parametric')
        expect(phone.locator('#controls h3',has_text='Parametric EQ')).to_be_visible()
        expect(phone.locator('#geq')).to_have_count(0)
        phone.locator('#controls .row[aria-label="Add point"]').click()
        expect(self.ui.locator('#peq-point-value')).to_have_text('Point: 1 of 1')
        expect(phone.locator('#controls .row.stepper',has_text='Frequency')).to_contain_text('1.00 kHz')
        expect(phone.locator('#controls .row.stepper',has_text='Gain')).to_contain_text('0.0 dB')
        expect(phone.locator('#controls .row.stepper',has_text='Q1.')).to_contain_text('1.41')
        phone.locator('#controls .row.stepper',has_text='Gain').locator('button[aria-label="More gain"]').click()
        expect(self.ui.locator('#peq-gain-value')).to_have_text('Gain: +0.5 dB')
        self.assertEqual(phone.evaluate('document.documentElement.scrollWidth'),390)
        phone.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/phone-peq.png')
        self.ui.evaluate('AirTizenEq.peq("peq-remove"); AirTizenEq.toggleMode()')
        phone.locator('#close').click()
        # Choices show a check mark; the TV's selection follows a tap.
        phone.locator('#tile-settings-overlay').click()
        expect(phone.locator('#controls [role=radio][aria-label="Dark"]')).to_have_attribute('aria-checked','true')
        phone.locator('#controls [role=radio][aria-label="Light"]').click()
        expect(self.ui.locator('#theme-light')).to_have_attribute('aria-pressed','true')
        expect(phone.locator('#controls [role=radio][aria-label="Dark"]')).to_have_attribute('aria-checked','false')
        phone.locator('#controls [role=radio][aria-label="Dark"]').click()
        expect(self.ui.locator('#theme-dark')).to_have_attribute('aria-pressed','true')
        phone.locator('#close').click()
        phone.locator('#tile-codec-panel').click()
        expect(phone.locator('#controls .row.stepper')).to_have_count(8)  # front, sub and rear delay, three levels, crossover, test frequency: − and +
        expect(phone.locator('#controls .row[aria-label^="Sub polarity"]')).to_have_count(1)
        phone.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/phone-codec.png')
        phone.locator('#close').click()
        phone.locator('#tile-diagnostics').click()
        expect(phone.locator('#controls')).to_contain_text('running')
        phone.locator('#close').click()
        # A new code locks the phone out.
        self.ui.locator('#phone-new').click()
        expect(phone.locator('#login')).to_be_visible(timeout=8000)
        expect(phone.locator('#login-error')).to_contain_text('signed out')
        # A computer cannot scan the QR code: it signs in with the 6 digits the TV shows.
        pc=self.browser.new_context(ignore_https_errors=True,viewport={'width':1280,'height':800}).new_page()
        pc.goto('https://127.0.0.1:45111/phone')
        expect(pc.locator('#login')).to_be_visible(); expect(pc.locator('#code')).to_be_focused()
        pc.locator('#code').fill('12')
        expect(pc.locator('#sign-in')).to_be_disabled()
        shown=self.ui.locator('#phone-code').inner_text().replace(' ','')
        wrong='%06d'%((int(shown)+1)%1000000)
        pc.locator('#code').fill(wrong)  # six digits sign in by themselves
        expect(pc.locator('#login-error')).to_contain_text('Wrong code')
        pc.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/pc-login.png')
        pc.locator('#code').fill(shown[:3]+' '+shown[3:])  # as the TV shows it
        expect(pc.locator('#tv')).to_have_class(re.compile(r'\blive\b'))
        expect(pc.locator('#login')).to_be_hidden()
        pc.reload(); expect(pc.locator('#tv')).to_have_class(re.compile(r'\blive\b'))  # remembered
        pc.context.close()
        self.ui.locator('#phone-toggle').click()
        expect(self.ui.locator('#phone-toggle')).to_have_text('Phone remote: Off')
        phone.context.close()

    def test_burn_in_gapless_and_update_check(self):
        """Burn-in protection shifts and dims only when on; Gapless reaches the receiver; a newer GitHub release shows on Home."""
        self.open_panel('#settings-action')
        expect(self.ui.locator('#burnin-toggle')).to_have_text('Burn-in protection: Off')
        self.ui.evaluate('AirTizenBurnTick()')
        self.assertEqual(self.ui.evaluate("document.getElementById('shell').style.transform"),'')  # off: nothing moves
        self.ui.locator('#burnin-toggle').click()
        expect(self.ui.locator('#burnin-toggle')).to_have_attribute('aria-pressed','true')
        box=self.ui.locator('#burnin-toggle').bounding_box(); self.assertLessEqual(box['y']+box['height'],1080)
        self.ui.evaluate('AirTizenBurnTick()')
        self.assertRegex(self.ui.evaluate("document.getElementById('shell').style.transform"),r'translate\(4px, ?2px\)')
        self.ui.evaluate('AirTizenBurnTick(); AirTizenBurnTick()')
        expect(self.ui.locator('body')).to_have_class(re.compile(r'\bburn-dim\b'))  # three idle minutes
        self.ui.locator('body').press('ArrowDown')
        expect(self.ui.locator('body')).not_to_have_class(re.compile(r'\bburn-dim\b'))
        self.ui.locator('#burnin-toggle').click()
        self.assertEqual(self.ui.evaluate("document.getElementById('shell').style.transform"),'')
        # Gapless: the receiver keeps queued audio and the Dolby stream across a FLUSH.
        self.open_panel('#nav-receiver')
        expect(self.ui.locator('#transition-toggle')).to_have_text('Track change: Off')
        for name in ('Gapless','Fade'):
            self.ui.locator('#transition-toggle').click()
            expect(self.ui.locator('#transition-toggle')).to_have_text('Track change: '+name)
            for _ in range(40):
                with urllib.request.urlopen('http://127.0.0.1:45110/status') as response: audio=json.load(response)['audio']
                if audio.get('transition')==name.lower(): break
                time.sleep(.1)
            self.assertEqual(audio['transition'],name.lower())
        self.ui.locator('#transition-toggle').click()
        expect(self.ui.locator('#transition-toggle')).to_have_text('Track change: Off')
        # Update check: a newer release is announced; the same one is not.
        latest={'tag':'v99.0.0'}
        self.page.route('https://api.github.com/**',lambda route: route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'*'},body=json.dumps({'tag_name':latest['tag']})))
        self.open_panel('#nav-about')
        self.ui.locator('#update-toggle').click(); expect(self.ui.locator('#update-toggle')).to_have_text('Update check: Off')
        self.ui.locator('#update-toggle').click()
        expect(self.ui.locator('#about-latest')).to_have_text('99.0.0 · update available')
        expect(self.ui.locator('#update-note')).to_contain_text('AirTizen 99.0.0 is available')
        latest['tag']='v'+self.ui.locator('#about-version').inner_text()
        self.ui.locator('#update-toggle').click(); self.ui.locator('#update-toggle').click()
        expect(self.ui.locator('#about-latest')).to_contain_text('up to date')
        expect(self.ui.locator('#update-note')).to_be_hidden()

    def test_protocols_panel_turns_dlna_off_and_on(self):
        """Protocols: each protocol has its own switch; DLNA off reaches the receiver, AirPlay stays on."""
        self.open_panel('#nav-protocols')
        expect(self.ui.locator('#proto-airplay')).to_have_text('On')
        expect(self.ui.locator('#dlna-toggle')).to_have_text('DLNA / UPnP: On')
        self.ui.locator('#dlna-toggle').click()
        expect(self.ui.locator('#dlna-toggle')).to_have_text('DLNA / UPnP: Off')
        expect(self.ui.locator('#dlna-toggle')).to_have_attribute('aria-pressed','false')
        with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
            status=json.loads(response.read())
        self.assertEqual(status['protocols']['dlna'],{'enabled':False,'running':False})
        self.assertEqual(status['service'],'running')
        self.ui.locator('#proto-phone').click()
        expect(self.ui.locator('#proto-phone')).to_have_text('Phone remote: On')
        self.ui.locator('#proto-phone').click()
        expect(self.ui.locator('#proto-phone')).to_have_text('Phone remote: Off')
        # MQTT: on shows the broker fields; a broker nobody listens on is reported, the password never.
        self.ui.locator('#mqtt-toggle').click()
        expect(self.ui.locator('#mqtt-state')).to_contain_text('Broker: an IPv4 address')
        self.page.wait_for_timeout(2500)  # the status poll must not replace the hint
        expect(self.ui.locator('#mqtt-state')).to_contain_text('Broker: an IPv4 address')
        self.ui.locator('#mqtt-broker').fill('127.0.0.1:1'); self.ui.locator('#mqtt-user').fill('ha'); self.ui.locator('#mqtt-pass').fill('hunter2')
        self.ui.locator('#mqtt-save').click()
        expect(self.ui.locator('#mqtt-state')).to_have_text(re.compile('Connecting|Error: broker not reachable'))
        with urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:45110/mqtt',headers={'X-AirTizen-Control':'1'})) as response:
            mqtt=response.read().decode()
        self.assertIn('127.0.0.1:1',mqtt); self.assertNotIn('hunter2',mqtt)
        for selector in ('#mqtt-toggle','#mqtt-pass','#mqtt-save'):
            box=self.ui.locator(selector).bounding_box(); self.assertLessEqual(box['y']+box['height'],1080,selector)
        self.page.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/protocols-mqtt.png')
        self.ui.locator('#mqtt-toggle').click()
        expect(self.ui.locator('#mqtt-toggle')).to_have_text('MQTT: Off')
        expect(self.ui.locator('#mqtt-fields')).to_be_hidden()
        for selector in ('#dlna-toggle','#snapcast-toggle','#snapcast-save','#proto-phone'):
            box=self.ui.locator(selector).bounding_box(); self.assertLessEqual(box['y']+box['height'],1080,selector)
        self.page.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/protocols.png')
        self.ui.locator('#dlna-toggle').click()
        expect(self.ui.locator('#dlna-toggle')).to_have_text('DLNA / UPnP: On')
        with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
            self.assertEqual(json.loads(response.read())['protocols']['dlna'],{'enabled':True,'running':True})

    @unittest.skipUnless(shutil.which('ffmpeg'),'needs ffmpeg')
    def pair_phone(self,**options):
        page=(ROOT/'app/remote.html').read_text()  # the sandboxed test frame needs CORS for it
        self.page.route('**/remote.html',lambda route: route.fulfill(status=200,content_type='text/html',headers={'Access-Control-Allow-Origin':'*'},body=page))
        self.open_panel('#nav-phone'); self.ui.locator('#phone-toggle').click()
        expect(self.ui.locator('#phone-code')).to_have_text(re.compile(r'^\d{3} \d{3}$'))
        phone=self.browser.new_context(ignore_https_errors=True,viewport={'width':390,'height':844},**options).new_page()
        phone.goto('https://127.0.0.1:45111/phone')
        phone.locator('#code').fill(self.ui.locator('#phone-code').inner_text().replace(' ',''))
        expect(phone.locator('#tv')).to_have_class(re.compile(r'\blive\b'),timeout=10000)
        return phone

    def test_phone_imports_autoeq_and_rew_filters(self):
        """A filter file picked on the phone plays as the TV's parametric EQ; a wrong one changes nothing."""
        autoeq=('Preamp: -6.1 dB\nFilter 1: ON LSC Fc 105 Hz Gain 6.4 dB Q 0.70\nFilter 2: ON PK Fc 8800 Hz Gain 5.1 dB Q 1.42\n'
            'Filter 3: ON PK Fc 118 Hz Gain -3.1 dB Q 0.50\nFilter 6: ON HSC Fc 10000 Hz Gain -2.1 dB Q 0.70\n')
        phone=self.pair_phone()
        parse=lambda text: phone.evaluate('t => AirTizenFilters(t)',text)
        want=[[1,105,64,70],[0,118,-31,50],[0,8800,51,142],[2,10000,-21,70]]
        self.assertEqual(parse(autoeq),{'points':want,'skipped':0,'adjusted':0})
        self.assertEqual(parse('\ufeff'+autoeq.replace('\n','\r\n'))['points'],want)
        # REW: padded columns, 1,234 Hz, decimal commas, unused slots, a notch AirTizen lacks, bandwidth for Q, an off filter.
        rew=parse('Filter Settings file\n\nRoom EQ V5.20\nEqualiser: Generic\nFilter  1: ON  PK       Fc    63,50 Hz  Gain  -5,0 dB  Q  4,00\n'
            'Filter  2: ON  PK       Fc   1,234 Hz  Gain   3.0 dB  Q 30.00\nFilter  3: ON  None\nFilter  4: ON  NO       Fc     800 Hz\n'
            'Filter  5: OFF PK       Fc    50.0 Hz  Gain -10.0 dB  Q  2.50\nFilter  6: ON  PEQ  Fc 100 Hz  Gain 1.0 dB  BW Oct 1.0\n'
            'Filter  7: ON  HP       Fc    30.0 Hz\nFilter 8: ON  PA   Fc   129.1Hz (  125 +2 )   Gain -18.5dB  BW/60 60.0\n')
        self.assertEqual(rew,{'points':[[4,30,0,71],[0,64,-50,400],[0,100,10,141],[0,129,-185,141],[0,1234,30,2000]],'skipped':1,'adjusted':1})
        # Shelves as Equalizer APO reads them: LS with a Q or a slope names the corner, a bare one the centre with S = 0.9.
        def shelf(gain,s): A=10**(gain/40); return round(100/((A+1/A)*(1/s-1)+2)**.5)
        self.assertEqual(parse('Filter: ON LS Fc 300 Hz Gain 5.0 dB\nFilter: ON LS 6dB Fc 50.0 Hz Gain 8 dB\nFilter: ON HS 12dB Fc 5000 Hz Gain -8 dB')['points'],
            [[1,round(50*10**(8/80/.5)),80,shelf(8,.5)],[1,300,50,shelf(5,.9)],[2,round(5000/10**(8/80)),-80,71]])
        for text,error in (('hello','No filters'),('GraphicEQ: 20 -3; 25 -2','graphic EQ'),('Channel: L\n'+autoeq,'left and right'),
                ('\n'.join('Filter %d: ON PK Fc %d Hz Gain 1 dB Q 1'%(k,100+k) for k in range(33)),'33 filters')):
            self.assertIn(error,parse(text)['error'])
        # From the file picker to the TV, and back.
        self.ui.evaluate('AirTizenEq.setBand(3,20)')
        phone.locator('#tile-eq-panel').click()
        phone.locator('#import-file').set_input_files({'name':'notes.txt','mimeType':'text/plain','buffer':b'milk, eggs'})
        expect(phone.locator('#import-note')).to_contain_text('No filters found')
        self.assertEqual(self.ui.evaluate('AirTizenEq.state().mode'),'graphic')
        phone.locator('#import-file').set_input_files({'name':'HD 650 ParametricEQ.txt','mimeType':'text/plain','buffer':autoeq.encode()})
        expect(phone.locator('#import-note')).to_contain_text('HD 650 ParametricEQ: 4 filters are playing.',timeout=9000)
        state=self.ui.evaluate('AirTizenEq.state()')
        self.assertEqual((state['points'],state['mode'],state['enabled'],state['headroom']),(want,'parametric',True,True))
        expect(self.ui.locator('#peq-point-value')).to_have_text('Point: 1 of 4')
        self.assertEqual(phone.evaluate('document.documentElement.scrollWidth'),390)
        phone.locator('#import-undo').click()
        expect(phone.locator('#import-note')).to_contain_text('from before is back',timeout=9000)
        state=self.ui.evaluate('AirTizenEq.state()')
        self.assertEqual((state['points'],state['mode'],state['gains'][3]),([],'graphic',20))

    def test_phone_backs_up_and_restores_every_setting(self):
        """One file holds every setting but the secrets; restoring it is all or nothing."""
        # A new setting has to be in the backup, or be named here as one that must not be.
        used=set(re.findall(r"'airtizen\.([\w-]+)'",''.join(f.read_text() for f in (ROOT/'app/js').glob('*.js'))))-{'last-log','receiverId','tls','phone'}
        table=re.search(r'var SETTINGS = \{(.*?)\};',(ROOT/'app/js/phone.js').read_text(),re.S).group(1)
        self.assertEqual(used,set(re.findall(r"'?([\w-]+)'?: (?:null|WORD|FLAG|LIGHT|/)",table)))
        # The app as its own page: the sandboxed frame used elsewhere cannot store settings.
        origin='http://127.0.0.1:'+str(self.server.server_port)
        def proxy(route):
            response=route.fetch(headers=dict(route.request.headers,origin='null'))
            route.fulfill(response=response,headers=dict(response.headers,**{'access-control-allow-origin':origin}))
        self.page.route('http://127.0.0.1:45110/**',proxy)
        self.page.goto(origin+'/index.html'); self.ui=self.page.main_frame
        expect(self.ui.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        phone=self.pair_phone(accept_downloads=True)
        store=lambda: self.ui.evaluate("() => { const o={}; for (let k=0;k<localStorage.length;k++) o[localStorage.key(k)]=localStorage.getItem(localStorage.key(k)); return o; }")
        self.ui.evaluate("""() => { AirTizenEq.setBand(3,20); AirTizenTuning.set(1500,14000,2500,2);
            const p=[]; for (let k=0;k<32;k++) p.push([0,100+k*600,-125,141]); AirTizenEq.importPoints(p);
            document.getElementById('style-vu').click(); localStorage.setItem('airtizen.receiverName','Living room');
            localStorage.setItem('airtizen.mqtt',JSON.stringify({on:false,broker:'192.168.1.10',topic:'tv',user:'me',pass:'secret-word'})); }""")
        phone.locator('#tile-settings-overlay').click()
        with phone.expect_download(timeout=12000) as got: phone.locator('#backup-save').click()
        self.assertRegex(got.value.suggested_filename,r'^AirTizen-settings-\d{4}-\d\d-\d\d\.json$')
        text=Path(got.value.path()).read_text(); data=json.loads(text); before=store()
        for secret in ('secret-word',before['airtizen.phone'][2:],'PRIVATE KEY'): self.assertNotIn(secret,text)
        self.assertEqual(data['settings']['output-tuning'],before['airtizen.output-tuning']); self.assertEqual(data['settings']['eq'],before['airtizen.eq'])
        self.assertEqual((data['settings']['style'],data['settings']['receiverName']),('vu','Living room'))
        expect(phone.locator('#backup-link')).to_be_visible(); self.assertEqual(phone.evaluate('document.documentElement.scrollWidth'),390)
        # Files that are not a backup, or hold one bad value, change nothing.
        asked=[]; phone.on('dialog',lambda d: (asked.append(d.message),d.accept()))
        def pick(value): phone.locator('#backup-restore-file').set_input_files({'name':'s.json','mimeType':'application/json','buffer':value.encode()})
        pick('{"a":1}'); expect(phone.locator('#backup-note')).to_contain_text('not an AirTizen settings file')
        pick(json.dumps(dict(data,format=2))); expect(phone.locator('#backup-note')).to_contain_text('newer AirTizen')
        for bad in ({'style':'elegant','phone':'1,'+'a'*32},{'style':'elegant','output':'mp3'},{'style':'elegant','eq':'[]'},{}):
            phone.evaluate("document.getElementById('backup-note').textContent=''")
            pick(json.dumps(dict(data,settings=bad))); expect(phone.locator('#backup-note')).to_contain_text('Nothing was changed',timeout=9000)
        self.assertEqual(store(),before)
        # Everything changed, then restored: the TV restarts with the settings of the file.
        self.ui.evaluate("() => { AirTizenEq.reset(); AirTizenTuning.set(0,0,0,0); document.getElementById('style-bars').click(); document.getElementById('meter-toggle').click(); window.beforeRestore=1; }")
        data['settings']['output']='ac3-4.1'; pick(json.dumps(data))
        expect(phone.locator('#backup-note')).to_contain_text('Restored. AirTizen is restarting',timeout=9000)
        self.assertIn('Dolby Digital output: only with a decoder',asked[-1])
        for _ in range(100):
            try:
                if self.ui.evaluate("!window.beforeRestore && document.body.className.indexOf('style-vu')>=0"): break
            except Exception: pass
            time.sleep(.1)
        after=store()
        for key in ('eq','output-tuning','style','receiverName','phone','receiverId','mqtt'): self.assertEqual(after.get('airtizen.'+key),before.get('airtizen.'+key),key)
        self.assertEqual((after['airtizen.output'],after['airtizen.meter']),('ac3-4.1','0'))
        self.assertEqual(self.ui.evaluate('AirTizenEq.state().points.length'),32)
        self.assertIn('Rear delay: 14.0 ms',self.ui.locator('#delay-value').text_content())
        # The phone stays paired and finds the TV again.
        expect(self.ui.locator('#phone-url')).to_contain_text(':45111/phone',timeout=10000)
        phone.locator('#close').click(); expect(phone.locator('#tile-eq-panel .value')).not_to_have_text('Off',timeout=9000)

    def test_phone_aligns_the_speakers(self):
        """The real sweep, encoded and decoded, through a room with known distances: the phone finds and sets them."""
        page=(ROOT/'app/remote.html').read_text()  # the sandboxed test frame needs CORS for it
        self.page.route('**/remote.html',lambda route: route.fulfill(status=200,content_type='text/html',headers={'Access-Control-Allow-Origin':'*'},body=page))
        self.open_panel('#nav-codec')
        for button in ('#codec-dts','#codec-dts','#channels-41'): self.ui.locator(button).click()
        self.page.keyboard.press('Escape')
        self.open_panel('#nav-phone')
        self.ui.locator('#phone-toggle').click()
        expect(self.ui.locator('#phone-code')).to_have_text(re.compile(r'^\d{3} \d{3}$'))
        context=self.browser.new_context(ignore_https_errors=True,viewport={'width':390,'height':844},permissions=['microphone'])
        phone=context.new_page(); phone.goto('https://127.0.0.1:45111/phone')
        phone.locator('#code').fill(self.ui.locator('#phone-code').inner_text())
        phone.locator('#tile-codec-panel').click()
        with tempfile.TemporaryDirectory() as folder:
            subprocess.run([str(ROOT/'native/build/airtizen_bitstream_test'),'sweep','dts-4.1',folder+'/a.mp4'],check=True)
            # Fronts 6 ms away, subwoofer 9 ms, rears 4 ms and wired the wrong way round; a clock 80 ppm off, and noise.
            room=('adelay=288S|288S|0|432S|192S|192S,pan=mono|c0=0.3*c0+0.3*c1+0.9*c3-0.3*c4-0.3*c5,asetrate=48004,aresample=48000,aeval=val(0)+0.002*(random(0)-0.5):c=same')
            raw=subprocess.run(['ffmpeg','-v','error','-i',folder+'/a.mp4','-af',room,'-f','s16le','-'],capture_output=True,check=True).stdout
        phone.evaluate("""(data) => { var b = atob(data), s = new Float32Array(b.length / 2), i, v;
            for (i = 0; i < s.length; i++) { v = b.charCodeAt(2 * i) | b.charCodeAt(2 * i + 1) << 8; s[i] = (v > 32767 ? v - 65536 : v) / 32768; }
            window.quiet = false;
            AirTizenAlign.record = function (seconds, ready) { ready(); return Promise.resolve({ samples: window.quiet ? new Float32Array(s.length) : s, rate: 48000 }); }; }""",base64.b64encode(raw).decode())
        audio=lambda: json.load(urllib.request.urlopen('http://127.0.0.1:45110/status'))['audio']
        found=lambda: (audio()['frontDelayUs'],audio()['rearDelayUs'],audio()['subDelayUs'],audio()['rearInverted'],audio()['subInverted'])
        phone.evaluate('window.quiet = true'); phone.locator('#align-start').click()
        expect(phone.locator('#align-note')).to_contain_text('Nothing was changed',timeout=20000)
        self.assertEqual(found(),(0,12000,0,False,False))
        phone.evaluate('window.quiet = false'); phone.locator('#align-start').click()
        expect(phone.locator('#align-note')).to_contain_text('Set on the TV',timeout=20000)
        for _ in range(60):
            if found()[3]: break
            time.sleep(.1)
        front,rear,sub,rear_inverted,sub_inverted=found()
        self.assertAlmostEqual(front,3000,delta=300); self.assertEqual(sub,0)
        self.assertAlmostEqual(rear,14000,delta=200)
        self.assertEqual((rear_inverted,sub_inverted),(True,False))
        # The curves, on the phone and by themselves on the TV: front and subwoofer in phase, and a flat sum.
        expect(phone.locator('#plot-phase')).to_be_visible()
        expect(self.ui.locator('#align-panel')).to_be_visible(); expect(self.ui.locator('#align-summary')).to_contain_text('Front delay 3.0 ms')
        plot=phone.evaluate("""() => AirTizenAlign.last"""); point=lambda hz: round(24*math.log2(hz/40))
        self.assertEqual(sorted(plot['phase']),['front','rear','sub'])
        for hz in (70,80,100,120,150):  # above, DTS carries no subwoofer sound
            apart=(plot['phase']['front'][point(hz)]-plot['phase']['sub'][point(hz)]+540)%360-180
            self.assertLess(abs(apart),15,hz)
        for hz in (50,80,120,190,300,1000,3000): self.assertLess(abs(plot['level']['sum'][point(hz)]),2,hz)
        self.assertLess(plot['level']['before'][point(120)],plot['level']['sum'][point(120)]-1)
        for hz in (300,1000,3000):
            apart=(plot['phase']['front'][point(hz)]-plot['phase']['rear'][point(hz)]+540)%360-180
            self.assertLess(abs(apart),60,hz)
        for el in self.ui.locator('#align-panel canvas, #align-panel button').all():
            box=el.bounding_box(); self.assertLessEqual(box['y']+box['height'],1040)
        self.page.screenshot(path=SHOTS+'tv-align.png'); phone.locator('#plot-level').scroll_into_view_if_needed(); phone.screenshot(path=SHOTS+'phone-align.png')
        self.ui.locator('#align-panel button').click(); expect(self.ui.locator('#show-align')).to_be_visible()
        phone.locator('#align-undo').click()
        for _ in range(60):
            if not found()[3]: break
            time.sleep(.1)
        self.assertEqual(found(),(0,12000,0,False,False))
        context.close()
        self.open_panel('#nav-phone'); self.ui.locator('#phone-toggle').click()

    def test_snapcast_toggle_and_server(self):
        """Protocols panel: Snapcast on asks the receiver to look for a server, or to connect to the one entered."""
        self.open_panel('#nav-protocols')
        expect(self.ui.locator('#snapcast-state')).to_have_text('Off')
        self.ui.locator('#snapcast-toggle').click()
        expect(self.ui.locator('#snapcast-toggle')).to_have_text('Snapcast multiroom: On')
        expect(self.ui.locator('#snapcast-state')).to_have_text(re.compile('Looking for a server|No server found'))
        self.ui.locator('#snapcast-host').fill('kitchen.local')
        self.ui.locator('#snapcast-save').click()
        expect(self.ui.locator('#snapcast-state')).to_contain_text('Server address')
        self.ui.locator('#snapcast-host').fill('127.0.0.1:1')
        self.ui.locator('#snapcast-save').click()
        expect(self.ui.locator('#snapcast-state')).to_have_text(re.compile('Connecting|Error'))
        for selector in ('#snapcast-toggle','#snapcast-host','#snapcast-save'):
            box=self.ui.locator(selector).bounding_box(); self.assertLessEqual(box['y']+box['height'],1080,selector)
        self.ui.locator('#snapcast-toggle').click()
        expect(self.ui.locator('#snapcast-toggle')).to_have_text('Snapcast multiroom: Off')
        for _ in range(30):  # the client thread may still be ending its last attempt
            with urllib.request.urlopen('http://127.0.0.1:45110/snapcast') as response: state=json.load(response)['state']
            if state=='off': break
            time.sleep(.1)
        self.assertEqual(state,'off')

    def test_govee_code_loads_only_when_turned_on(self):
        self.assertFalse(self.ui.evaluate("!!window.AirTizenLights || !!document.querySelector('script[src*=lights]')"))
        self.open_panel('#nav-lights')
        expect(self.ui.locator('#lights-brightness')).to_be_hidden()
        self.ui.locator('#lights-toggle').click()
        expect(self.ui.locator('#lights-toggle')).to_have_text('Govee light: On')
        expect(self.ui.locator('#lights-brightness')).to_be_visible()
        self.assertTrue(self.ui.evaluate("!!window.AirTizenLights"))
        self.ui.locator('#lights-toggle').click()
        expect(self.ui.locator('#lights-toggle')).to_have_text('Govee light: Off')
        expect(self.ui.locator('#lights-brightness')).to_be_hidden()
        self.ui.locator('#wled-toggle').click()
        expect(self.ui.locator('#wled-toggle')).to_have_text('WLED light: On')
        expect(self.ui.locator('#wled-note')).to_contain_text('WLED')
        for _ in range(30):
            if json.load(urllib.request.urlopen('http://127.0.0.1:45110/wled'))['state'] != 'idle': break
            time.sleep(.1)
        self.assertNotEqual(json.load(urllib.request.urlopen('http://127.0.0.1:45110/wled'))['state'], 'idle')
        self.ui.locator('#wled-toggle').click()
        expect(self.ui.locator('#wled-toggle')).to_have_text('WLED light: Off')

    def test_real_bridge_and_control(self):
        self.assertIn('Host test mode',self.ui.locator('#capability-note').inner_text())
        self.open_panel('#nav-receiver')
        self.ui.get_by_role('button',name='Stop receiver',exact=True).click()
        self.ui.get_by_role('button',name='Start receiver',exact=True).wait_for()  # the panel itself shows it
        self.page.mouse.click(1910,1070)  # an open panel hides Home
        self.ui.get_by_role('heading',name='Receiver stopped',exact=True).wait_for()
        self.open_panel('#nav-receiver')
        self.ui.get_by_role('button',name='Start receiver',exact=True).click()
        self.ui.get_by_role('button',name='Stop receiver',exact=True).wait_for()
        self.page.mouse.click(1910,1070)  # an open panel hides Home
        self.ui.get_by_role('heading',name='Receiver test mode').wait_for()

    def test_developer_toggle_and_logs(self):
        self.assertFalse(self.ui.locator('#log-overlay').is_visible())
        self.open_panel('#settings-action')
        self.assertFalse(self.ui.locator('#diagnostics-action').is_visible())
        self.assertFalse(self.ui.locator('#discovery-toggle').is_visible())
        self.ui.get_by_role('button',name='Developer mode: Off').click()
        self.assertEqual(self.ui.locator('#developer-toggle').get_attribute('aria-pressed'),'true')
        self.ui.get_by_role('button',name='Open diagnostics').click()
        expect(self.ui.locator('#full-log')).to_contain_text('Developer mode: logging on')  # nothing is logged before
        self.assertIn('WebAssembly:',self.ui.locator('#runtime-details').inner_text())
        self.assertTrue(self.ui.locator('#diagnostics-action').is_visible())
        self.page.keyboard.press('Escape');self.page.keyboard.press('Escape')
        expect(self.ui.locator('#sidebar')).to_have_attribute('aria-hidden','true')  # a busy computer handles the second Escape later
        self.assertFalse(self.ui.locator('#log-overlay').is_visible())
        self.open_panel('#settings-action')
        self.assertTrue(self.ui.get_by_role('button',name='Developer mode: On').is_visible())

    def test_developer_discovery_profile_switch(self):
        try:
            self.open_panel('#settings-action')
            self.ui.get_by_role('button',name='Developer mode: Off').click()
            expect(self.ui.locator('#discovery-note')).to_be_visible()
            expect(self.ui.get_by_role('button',name='Discovery profile: UxPlay test')).to_be_visible()
            self.ui.get_by_role('button',name='Discovery profile: UxPlay test').click()
            expect(self.ui.get_by_role('button',name='Discovery profile: Native')).to_be_visible()
            self.ui.get_by_role('button',name='Discovery profile: Native').click()
            expect(self.ui.get_by_role('button',name='Discovery profile: UxPlay test')).to_be_visible()
            with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:state=json.load(response)
            self.assertEqual(state['discovery']['features'],'0x5A7FFEF7,0x0')
            self.assertEqual(state['discovery']['model'],'AppleTV3,2')
            self.assertEqual(state['discovery']['implementedFeatures'],'0x4803a393,0x0')
            self.assertFalse(state['capabilities']['productionReady'])
            self.ui.get_by_role('button',name='Open diagnostics').click()
            expect(self.ui.locator('#runtime-details')).to_contain_text('Discovery: uxplay-test')
            panel=self.ui.locator('#log-overlay').bounding_box()
            for button in self.ui.locator('#log-overlay button').all():
                box=button.bounding_box();self.assertLessEqual(box['y']+box['height'],panel['y']+panel['height'])
            self.page.keyboard.press('Escape');self.page.keyboard.press('Escape')
            self.open_panel('#settings-action')
            self.ui.get_by_role('button',name='Discovery profile: UxPlay test').click()
            expect(self.ui.get_by_role('button',name='Discovery profile: Native')).to_be_visible()
            self.settle()  # layout, not the focus zoom or an animation still running on a loaded CPU
            for button in self.ui.locator('#settings-overlay button:visible').all():
                box=button.bounding_box();self.assertGreaterEqual(box['y'],0);self.assertLessEqual(box['y']+box['height'],1080,button.get_attribute('id'))
        finally:
            request=urllib.request.Request('http://127.0.0.1:45110/discovery/native',method='POST',headers={'X-AirTizen-Control':'1'})
            urllib.request.urlopen(request,timeout=3).close()

    def test_discovery_preference_survives_reload_and_status_is_coalesced(self):
        # Give this storage test a real HTTP origin. Proxy only its control
        # requests to the runtime's permitted null origin; production CORS is
        # unchanged. The opaque sandbox used elsewhere cannot store settings.
        origin='http://127.0.0.1:'+str(self.server.server_port)
        def proxy(route):
            response=route.fetch(headers=dict(route.request.headers,origin='null'))
            route.fulfill(response=response,headers=dict(response.headers,**{'access-control-allow-origin':origin}))
        self.page.route('http://127.0.0.1:45110/**',proxy)
        self.context.add_init_script("if (!localStorage.getItem('airtizen.discovery-profile')) localStorage.setItem('airtizen.discovery-profile','native');")
        self.page.goto(origin+'/index.html')
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        self.page.evaluate('AirTizenVideo.stop()')
        result=self.page.evaluate("""() => new Promise(resolve => AirTizenBridge.status(resolve))""")
        self.assertEqual(result['discovery']['profile'],'native')
        result=self.page.evaluate("""() => new Promise(resolve => AirTizenBridge.discovery('uxplay-test',resolve))""")
        self.assertTrue(result['ok'])
        self.assertEqual(self.page.evaluate("localStorage.getItem('airtizen.discovery-profile')"),'uxplay-test')
        request=urllib.request.Request('http://127.0.0.1:45110/discovery/native',method='POST',headers={'X-AirTizen-Control':'1'})
        urllib.request.urlopen(request,timeout=3).close()
        restores=[]
        self.page.on('request',lambda request: restores.append(request.url) if '/discovery/' in request.url else None)
        self.page.reload()
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        self.page.evaluate('AirTizenVideo.stop()')
        calls=[]
        self.page.on('request',lambda request: calls.append(request.url) if '/status' in request.url else None)
        results=self.page.evaluate("""() => Promise.all([1,2,3,4,5].map(() => new Promise(resolve => AirTizenBridge.status(resolve))))""")
        # Concurrent callers share one request, or a result fetched moments ago.
        self.assertLessEqual(len(calls),1)
        self.assertTrue(all(result['discovery']['profile']=='uxplay-test' for result in results))
        self.assertEqual(restores,['http://127.0.0.1:45110/discovery/uxplay-test'])
        self.assertEqual(self.page.evaluate("localStorage.getItem('airtizen.discovery-profile')"),'uxplay-test')

    def focused(self):
        return self.ui.evaluate('document.activeElement && document.activeElement.id')

    def test_remote_navigation_and_layout(self):
        # Chrome blocks script focus in a cross-origin iframe until the user
        # interacts with it; the TV app is a top-level document. Click first.
        self.ui.locator('#hero-status').click()
        self.ui.locator('#menu-button').focus()
        self.assertEqual(self.focused(),'menu-button')
        self.page.keyboard.press('Enter')
        expect(self.ui.locator('#sidebar')).to_have_attribute('aria-hidden','false')
        self.assertEqual(self.focused(),'nav-home')
        for _ in range(7): self.page.keyboard.press('ArrowDown')
        self.assertEqual(self.focused(),'settings-action')
        self.page.keyboard.press('ArrowRight')
        self.assertTrue(self.ui.locator('#settings-overlay').is_visible())
        self.assertEqual(self.focused(),'style-elegant')
        self.page.keyboard.press('Escape')
        self.assertEqual(self.focused(),'settings-action')
        for _ in range(5): self.page.keyboard.press('ArrowUp')
        self.assertEqual(self.focused(),'nav-eq')
        self.page.keyboard.press('Enter')
        self.assertTrue(self.ui.locator('#eq-panel').is_visible())
        self.assertFalse(self.ui.locator('#settings-overlay').is_visible())
        for _ in range(7): self.page.keyboard.press('ArrowRight')
        self.assertEqual(self.focused(),'eq-bands')
        for selector in ('#eq-panel','#eq-stage','#eq-readout'):
            box=self.ui.locator(selector).bounding_box()
            self.assertGreaterEqual(box['x'],0);self.assertLessEqual(box['x']+box['width'],1920);self.assertLessEqual(box['y']+box['height'],1080)
        self.page.keyboard.press('Escape');self.page.keyboard.press('Escape');self.page.keyboard.press('Escape')
        expect(self.ui.locator('#sidebar')).to_have_attribute('aria-hidden','true')
        self.assertEqual(self.focused(),'menu-button')
        for selector in ('#topbar','#home','footer','#menu-button'):
            box=self.ui.locator(selector).bounding_box()
            self.assertGreaterEqual(box['x'],0)
            self.assertGreaterEqual(box['y'],0)
            self.assertLessEqual(box['x']+box['width'],1920)
            self.assertLessEqual(box['y']+box['height'],1080)
        self.page.screenshot(path='/tmp/airtizen-ui.png')

    def test_animation_under_resting_pointer_keeps_remote_focus(self):
        # A pointer parked over the menu area must not take focus when the
        # sidebar animates in under it; only real movement does.
        self.ui.locator('#hero-status').click()
        self.page.mouse.move(200,265)
        self.ui.wait_for_timeout(300)
        self.ui.locator('#menu-button').focus()
        self.page.keyboard.press('Enter')
        self.ui.wait_for_timeout(700)
        self.assertEqual(self.focused(),'nav-home')
        self.page.mouse.move(210,270)
        self.assertEqual(self.focused(),'nav-phone')

    def test_pointer_hover_follows_remote_focus(self):
        self.ui.locator('#menu-button').click()
        self.ui.locator('#nav-receiver').hover()
        self.assertEqual(self.focused(),'nav-receiver')
        self.page.keyboard.press('ArrowDown')
        self.assertEqual(self.focused(),'nav-protocols')
        self.ui.locator('#nav-eq').click()
        self.ui.locator('#eq-reset').hover()
        self.assertEqual(self.focused(),'eq-reset')
        bands=self.ui.locator('#eq-bands');box=bands.bounding_box()
        # Drag band 2 up to about +6 dB (11 px per dB above the 150 px centre line).
        self.page.mouse.move(box['x']+2*38+19,box['y']+150);self.page.mouse.down()
        self.page.mouse.move(box['x']+2*38+19,box['y']+150-66);self.page.mouse.up()
        self.assertEqual(self.focused(),'eq-bands')
        expect(self.ui.locator('#eq-band-value')).to_have_text('+6.0 dB')
        self.page.keyboard.press('Enter')
        expect(self.ui.locator('#eq-band-value')).to_have_text('0.0 dB')
        # Remote keys continue from the pointer position; focus loss recovers.
        self.page.keyboard.press('ArrowUp')
        expect(self.ui.locator('#eq-band-value')).to_have_text('+0.5 dB')
        self.ui.locator('#eq-title').click()  # clicking a non-control drops focus to <body>
        self.assertEqual(self.focused(),'')
        self.page.keyboard.press('ArrowDown')
        self.assertEqual(self.focused(),'eq-toggle')
        self.ui.locator('#eq-reset').click()

    def test_reset_settings_and_delete_logs(self):
        origin='http://127.0.0.1:'+str(self.server.server_port)
        sent=[]
        def proxy(route):
            if '/logging/' in route.request.url: sent.append(route.request.url.rsplit('/',1)[1])
            response=route.fetch(headers=dict(route.request.headers,origin='null'))
            route.fulfill(response=response,headers=dict(response.headers,**{'access-control-allow-origin':origin}))
        self.page.route('http://127.0.0.1:45110/**',proxy)
        self.page.goto(origin+'/index.html')
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        self.page.evaluate("localStorage.setItem('airtizen.style','vinyl');localStorage.setItem('airtizen.receiverId','keep-me')")
        self.page.locator('#menu-button').click();self.page.locator('#settings-action').click()
        sent.clear();self.page.locator('#clear-logs').click()
        expect(self.page.locator('#clear-logs')).to_have_text('Press OK again to confirm')
        self.assertEqual(sent,[])  # one press does nothing
        self.page.locator('#clear-logs').click()
        for _ in range(40):
            if sent: break
            self.page.wait_for_timeout(50)
        self.assertEqual(sent[0],'0')
        self.page.locator('#reset-settings').click();self.page.locator('#reset-settings').click()
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        self.assertEqual(self.page.evaluate("localStorage.getItem('airtizen.style')"),'elegant')  # back to default
        self.assertEqual(self.page.evaluate("localStorage.getItem('airtizen.receiverId')"),'keep-me')
        self.page.evaluate("localStorage.removeItem('airtizen.receiverId')")

    def test_graphic_eq_persists_and_reaches_receiver(self):
        origin='http://127.0.0.1:'+str(self.server.server_port)
        sent=[]
        def proxy(route):
            if '/eq/' in route.request.url: sent.append(route.request.url.split('/eq/',1)[1])
            response=route.fetch(headers=dict(route.request.headers,origin='null'))
            route.fulfill(response=response,headers=dict(response.headers,**{'access-control-allow-origin':origin}))
        self.page.route('http://127.0.0.1:45110/**',proxy)
        self.page.goto(origin+'/index.html')
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        self.page.locator('#menu-button').click();self.page.locator('#nav-eq').click()
        expect(self.page.locator('#eq-bands .band')).to_have_count(32)
        self.page.locator('#eq-preset').click()
        expect(self.page.locator('#eq-preset')).to_have_text('Preset: Bass Boost')
        expect(self.page.locator('#eq-toggle')).to_have_text('EQ: On')
        self.page.locator('#eq-bands').focus()
        for _ in range(4): self.page.keyboard.press('ArrowRight')
        self.page.keyboard.press('ArrowUp');self.page.keyboard.press('ArrowUp')
        expect(self.page.locator('#eq-band-value')).to_have_text('+1.0 dB')
        expect(self.page.locator('#eq-preset')).to_have_text('Preset: Custom')
        saved=json.loads(self.page.evaluate("localStorage.getItem('airtizen.eq')"))
        self.assertTrue(saved['enabled']);self.assertEqual(len(saved['gains']),32);self.assertEqual(saved['gains'][19],10)
        # Choosing a preset never loses the user's own curve: it comes round again as Custom.
        self.page.locator('#eq-preset').click()
        expect(self.page.locator('#eq-preset')).to_have_text('Preset: Flat')
        for _ in range(9): self.page.locator('#eq-preset').click()
        expect(self.page.locator('#eq-preset')).to_have_text('Preset: Custom')
        self.assertEqual(self.page.evaluate('AirTizenEq.state().gains[19]'),10)
        self.assertEqual(json.loads(self.page.evaluate("localStorage.getItem('airtizen.eq')"))['custom'][19],10)
        expected=self.page.evaluate('AirTizenEq.csv()')
        for _ in range(40):
            if sent and sent[-1]==expected: break
            self.page.wait_for_timeout(50)
        self.assertEqual(sent[-1],expected)
        sent.clear();self.page.reload()
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        for _ in range(40):
            if sent: break
            self.page.wait_for_timeout(50)
        self.assertEqual(sent[-1],expected)
        self.page.evaluate("localStorage.removeItem('airtizen.eq')")
        flat=urllib.request.Request('http://127.0.0.1:45110/eq/0,0'+',0'*32,method='POST',headers={'X-AirTizen-Control':'1'})
        urllib.request.urlopen(flat,timeout=3).close()

    def test_parametric_eq_points_reach_receiver(self):
        """Parametric EQ: only the points the user adds (up to 32), on the curve, saved and sent to the receiver."""
        origin='http://127.0.0.1:'+str(self.server.server_port)
        sent=[]; answers=[]
        def proxy(route):
            response=route.fetch(headers=dict(route.request.headers,origin='null'))
            if route.request.url.endswith('/peq'): sent.append(route.request.post_data); answers.append(response.status)
            route.fulfill(response=response,headers=dict(response.headers,**{'access-control-allow-origin':origin}))
        self.page.route('http://127.0.0.1:45110/**',proxy)
        self.page.goto(origin+'/index.html')
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        self.page.locator('#menu-button').click();self.page.locator('#nav-eq').click()
        self.page.locator('#eq-mode').click()
        expect(self.page.locator('#eq-mode')).to_have_text('Mode: Parametric')
        expect(self.page.locator('#eq-bands')).to_be_hidden()
        expect(self.page.locator('#peq-point-value')).to_have_text('Point: none')
        expect(self.page.locator('#peq-remove')).to_be_disabled()
        expect(self.page.locator('#eq-preset')).to_be_disabled()
        self.page.locator('#peq-add').click()
        expect(self.page.locator('#peq-point-value')).to_have_text('Point: 1 of 1')
        expect(self.page.locator('#peq-freq-value')).to_have_text('Frequency: 1.00 kHz')
        expect(self.page.locator('#eq-band-value')).to_have_text('1.00 kHz · step 1/3 oct')
        for _ in range(6): self.page.locator('#peq-gain-up').click()
        self.page.locator('#peq-freq-up').click()
        expect(self.page.locator('#peq-freq-value')).to_contain_text('1.26 kHz')
        self.page.locator('#peq-freq-value').click()  # fine steps
        expect(self.page.locator('#eq-band-value')).to_have_text('1.26 kHz · step 1/24 oct')
        self.page.locator('#peq-add').click()  # in the widest gap: between 20 Hz and 1.26 kHz
        expect(self.page.locator('#peq-point-value')).to_have_text('Point: 1 of 2')
        expect(self.page.locator('#peq-freq-value')).to_contain_text('159 Hz')
        self.page.locator('#peq-type').click()
        expect(self.page.locator('#peq-type')).to_have_text('Type: Low shelf')
        expect(self.page.locator('#peq-q-value')).to_have_text('Q: 0.71')
        for _ in range(4): self.page.locator('#peq-gain-down').click()
        expect(self.page.locator('#peq-gain-value')).to_have_text('Gain: -2.0 dB')
        expected='1,2,1,159,-20,71,0,1260,30,141'
        self.assertEqual(self.page.evaluate('AirTizenEq.peqCsv()'),expected)
        for _ in range(60):
            if sent and sent[-1]==expected: break
            self.page.wait_for_timeout(50)
        self.assertEqual((sent[-1],answers[-1]),(expected,200))  # the receiver took it
        # A pass filter has no gain.
        self.page.locator('#peq-point-up').click()
        for _ in range(3): self.page.locator('#peq-type').click()
        expect(self.page.locator('#peq-type')).to_have_text('Type: Low pass')
        expect(self.page.locator('#peq-gain-up')).to_be_disabled()
        for selector in ('#eq-panel','#eq-stage','#peq-editor','#peq-q-up'):
            box=self.page.locator(selector).bounding_box()
            self.assertGreaterEqual(box['x'],0);self.assertLessEqual(box['x']+box['width'],1920);self.assertLessEqual(box['y']+box['height'],1080)
        self.page.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/peq.png')
        for _ in range(40): self.page.evaluate('AirTizenEq.peq("peq-add")')
        self.assertEqual(self.page.evaluate('AirTizenEq.state().points.length'),32)
        expect(self.page.locator('#peq-add')).to_be_disabled()
        self.page.reload()
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        self.assertEqual((self.page.evaluate('AirTizenEq.state().mode'),len(self.page.evaluate('AirTizenEq.state().points'))),('parametric',32))
        for _ in range(60):
            if sent and sent[-1].startswith('1,32,'): break
            self.page.wait_for_timeout(50)
        self.assertEqual(answers[-1],200)
        self.page.evaluate("localStorage.removeItem('airtizen.eq')")
        urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:45110/peq',data=b'0,0',method='POST',headers={'X-AirTizen-Control':'1'}),timeout=3).close()
        flat=urllib.request.Request('http://127.0.0.1:45110/eq/0,0'+',0'*32,method='POST',headers={'X-AirTizen-Control':'1'})
        urllib.request.urlopen(flat,timeout=3).close()

    def test_embedded_module_uses_tv_network(self):
        self.context.add_init_script("""window.tizen={systeminfo:{getPropertyValue:function(name,ok,error){
            if(name==='ETHERNET_NETWORK')ok({ipAddress:'192.0.2.20'});
            else error({message:'inactive'});
        }}};""")
        self.page.goto('http://127.0.0.1:'+str(self.server.server_port)+'/index.html')
        module=self.page.locator('#receiver-module embed')
        expect(module).to_have_attribute('type','application/x-nacl')
        expect(module).to_have_attribute('src','receiver/receiver.nmf')
        expect(module).to_have_attribute('receiver-ip','192.0.2.20')
        token=module.get_attribute('receiver-token')
        self.assertRegex(token,r'^[0-9a-f]{64}$')
        self.assertNotIn(token,self.page.evaluate('JSON.stringify(window.AirTizenEmbedded)'))
        identity=module.get_attribute('receiver-id')
        self.assertRegex(identity,r'^[0-9A-F]{12}$')
        self.assertEqual(int(identity[:2],16)&3,2)
        self.page.reload()
        expect(self.page.locator('#receiver-module embed')).to_have_attribute('receiver-id',identity)
        self.assertNotEqual(self.page.locator('#receiver-module embed').get_attribute('receiver-token'),token)
        # This checks bootstrap parameters only; desktop Chrome cannot execute NaCl.
        self.page.locator('#receiver-module').evaluate("el => el.dispatchEvent(new Event('error'))")
        self.assertEqual(self.page.evaluate('window.AirTizenEmbedded.phase'),'failed')

    def test_embedded_module_rejects_missing_lan(self):
        self.context.add_init_script("""window.tizen={systeminfo:{getPropertyValue:function(name,ok){
            ok({ipAddress:'127.0.0.1'});
        }}};""")
        self.page.goto('http://127.0.0.1:'+str(self.server.server_port)+'/index.html')
        self.assertEqual(self.page.locator('#receiver-module').count(),0)
        self.assertEqual(self.page.evaluate('window.AirTizenEmbedded.phase'),'failed')
        self.assertIn('No active TV IPv4',self.page.evaluate('window.AirTizenEmbedded.error'))

    def test_platform_mac_stays_stable_without_browser_storage(self):
        self.context.add_init_script("""Object.defineProperty(window,'localStorage',{get:function(){throw new Error('storage disabled');}});
            window.tizen={systeminfo:{getPropertyValue:function(name,ok){
                ok({ipAddress:'192.0.2.20',macAddress:'00:11:22:33:44:66'});
            }}};""")
        url='http://127.0.0.1:'+str(self.server.server_port)+'/index.html'
        for _ in range(2):
            self.page.goto(url)
            expect(self.page.locator('#receiver-module embed')).to_have_attribute('receiver-id','001122334466')

    def test_saved_receiver_identity_survives_new_mac_source(self):
        self.context.add_init_script("""localStorage.setItem('airtizen.receiverId','D21122334466');
            window.tizen={systeminfo:{getPropertyValue:function(name,ok){
                ok({ipAddress:'192.0.2.20',macAddress:'00:11:22:33:44:66'});
            }}};""")
        self.page.goto('http://127.0.0.1:'+str(self.server.server_port)+'/index.html')
        expect(self.page.locator('#receiver-module embed')).to_have_attribute('receiver-id','D21122334466')

    def test_missing_mac_and_unusable_storage_does_not_change_identity_silently(self):
        self.context.add_init_script("""Object.defineProperty(window,'localStorage',{get:function(){throw new Error('storage disabled');}});
            window.tizen={systeminfo:{getPropertyValue:function(name,ok){
                ok({ipAddress:'192.0.2.20',macAddress:'FF:FF:FF:FF:FF:FF'});
            }}};""")
        self.page.goto('http://127.0.0.1:'+str(self.server.server_port)+'/index.html')
        self.assertEqual(self.page.locator('#receiver-module').count(),0)
        self.assertEqual(self.page.evaluate('window.AirTizenEmbedded.phase'),'failed')
        self.assertIn('Receiver identity cannot be saved',self.page.evaluate('window.AirTizenEmbedded.error'))

    def test_remote_text_is_not_html(self):
        with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
            data=json.load(response)
        data['status']['connected']=True
        data['status']['device']='<img src=x onerror="window.injected=true">'
        data['nowPlaying']={'title':'<script>window.injected=true</script>', 'artist':'A' * 256, 'album':'B' * 256}
        self.page.route('http://127.0.0.1:45110/status*',lambda route:route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'null'},body=json.dumps(data)))
        expect(self.ui.locator('#device-name')).to_have_text(data['status']['device'])
        self.assertEqual(self.ui.locator('#device-name img').count(),0)
        expect(self.ui.locator('#track-title')).to_have_text(data['nowPlaying']['title'])
        self.assertEqual(self.ui.locator('#track-title script').count(),0)
        expect(self.ui.locator('#now')).to_be_visible()
        expect(self.ui.locator('#home')).not_to_be_visible()
        for selector in ('#now', '#track-title', '#track-artist', '#cover-art', '.progress'):
            box=self.ui.locator(selector).bounding_box()
            self.assertGreaterEqual(box['x'],0)
            self.assertLessEqual(box['x']+box['width'],1920)
            self.assertLessEqual(box['y']+box['height'],1080)
        self.assertIsNone(self.ui.evaluate('window.injected'))

    def test_idle_home_rests_and_panels_stand_alone(self):
        """Nothing moves on an idle Home, no style sheet asks for a blur, and an open panel hides the text it would cut through."""
        for sheet in ('app/css/app.css','app/remote.html'):
            code=re.sub(r'/\*.*?\*/','',(ROOT/sheet).read_text(),flags=re.S)
            self.assertNotRegex(code,r'backdrop-filter|filter:\s*blur|animation:[^;}]*infinite alternate',sheet)
        self.assertNotIn('var(--',(ROOT/'app/css/app.css').read_text())  # Chromium 47 has no custom properties
        self.page.wait_for_timeout(1500)  # the entrance
        self.assertEqual(self.ui.evaluate("document.getAnimations().filter(a => a.playState === 'running').length"),0)
        self.open_panel('#settings-action'); self.settle()
        expect(self.ui.locator('#home')).to_be_hidden()
        self.page.mouse.click(1910,1070)
        expect(self.ui.locator('#sidebar')).to_have_attribute('aria-hidden','true')
        expect(self.ui.locator('#home')).to_be_visible(); self.assertEqual(self.focused(),'menu-button')

    def test_lyrics_style_follows_the_song(self):
        """Lyrics: synced lines from LRCLIB beside the cover, the current one lit word by word; no lookup in other styles."""
        with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
            data=json.load(response)
        data['status'].update(connected=True,device='iPhone',audio='paused',codec='ALAC',rate='44100')  # paused: the position holds still
        data['nowPlaying']={'title':'Rock Your Body','artist':'Justin Timberlake','album':'Justified','artwork':0,'positionSamples':44100*60,'durationSamples':44100*267}
        self.page.route('http://127.0.0.1:45110/status*',lambda route:route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'null'},body=json.dumps(data)))
        asked=[]
        synced='[00:50.00]First line here\n[00:59.00]Just lemme rock you till the break of day\n[01:02.00]\n[01:03.50]Dance with me\n[01:08.00]I don\'t mean no harm'
        def lrclib(route):
            asked.append(route.request.url)
            if '/api/get?' in route.request.url:
                route.fulfill(status=404,headers={'Access-Control-Allow-Origin':'*'},body='{}')
            else:  # search: the synced one with the closest length wins
                route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'*'},body=json.dumps([
                    {'duration':200,'syncedLyrics':'[00:01.00]wrong','plainLyrics':'wrong'},
                    {'duration':266,'instrumental':False,'syncedLyrics':synced,'plainLyrics':'x'},
                    {'duration':267,'plainLyrics':'only plain'}]))
        self.page.route('https://lrclib.net/**',lrclib)
        expect(self.ui.locator('#now')).to_be_visible()
        self.page.wait_for_timeout(600)
        self.assertEqual(asked,[])  # Elegant: nothing leaves the TV
        self.assertEqual(self.ui.evaluate("AirTizenLyrics.parse('[00:03.5][00:01]a\\n[00:02.00]b').map(function(l){return l.t+l.text})"),['1a','2b','3.5a'])
        self.open_panel('#settings-action')
        self.ui.locator('#style-lyrics').click()
        expect(self.ui.locator('#style-lyrics')).to_have_attribute('aria-pressed','true')
        self.page.mouse.click(1910,1070)
        expect(self.ui.locator('#sidebar')).to_have_attribute('aria-hidden','true')
        now=self.ui.locator('#lyrics-lines .lyric.now')
        expect(now).to_have_text('Just lemme rock you till the break of day')
        self.assertIn('track_name=Rock%20Your%20Body',asked[0]); self.assertIn('duration=267',asked[0])
        self.page.wait_for_timeout(900)  # the scroll
        self.assertAlmostEqual(now.bounding_box()['y'],300,delta=2)  # the first line found is already in its place, not only the next one
        self.assertGreater(self.ui.locator('#lyrics-lines .lyric.now span.lit').count(),1)  # a second in: the first words
        self.assertLess(self.ui.locator('#lyrics-lines .lyric.now span.lit').count(),9)
        data['status']['audio']='playing'
        expect(self.ui.locator('#lyrics-lines .lyric.gap.now')).to_have_count(1,timeout=5000)  # the instrumental gap at 1:02
        expect(self.ui.locator('#lyrics-lines .lyric').nth(0)).to_have_class(re.compile(r'\bpast\b'))
        for selector in ('#cover-art','#track-title','#lyrics'):
            box=self.ui.locator(selector).bounding_box()
            self.assertGreaterEqual(box['x'],0); self.assertLessEqual(box['x']+box['width'],1920); self.assertLessEqual(box['y']+box['height'],1080)
        cover=self.ui.locator('#cover-art').bounding_box(); title=self.ui.locator('#track-title').bounding_box()
        self.assertGreater(title['y'],cover['y']+cover['height'])  # title and artist under the cover
        self.page.screenshot(path='/tmp/claude-1000/-home-g14-airtizen/d68fa318-bcff-4820-95a3-ae07006c6ac2/scratchpad/lyrics.png')
        # No lyrics: the Elegant layout with a quiet note.
        data['nowPlaying']=dict(data['nowPlaying'],title='Unknown Song')
        self.page.unroute('https://lrclib.net/**')
        self.page.route('https://lrclib.net/**',lambda route:route.fulfill(status=200 if 'search' in route.request.url else 404,content_type='application/json',headers={'Access-Control-Allow-Origin':'*'},body='[]' if 'search' in route.request.url else '{}'))
        expect(self.ui.locator('#lyrics-note')).to_have_text('No lyrics found for this song',timeout=8000)
        expect(self.ui.locator('#lyrics')).to_be_hidden()
        expect(self.ui.locator('.progress')).to_be_visible()

    def test_graphics_follow_the_theme(self):
        ink="""() => { const c=document.getElementById('eq-curve'), d=c.getContext('2d').getImageData(600,140,1,20).data;
            let best=0,at=0; for(let i=0;i<d.length;i+=4) if(d[i+3]>best){best=d[i+3];at=d[i];} return best>150?at:-1; }"""
        self.open_panel('#nav-eq'); self.ui.wait_for_timeout(300); self.assertGreater(self.ui.evaluate(ink),200) # white line on the dark panel
        self.ui.evaluate("AirTizenEq.setBand(16,1)")
        self.open_panel('#settings-action'); self.ui.locator('#theme-light').click()
        self.ui.wait_for_timeout(300); self.assertIn(self.ui.evaluate(ink),range(60)) # dark on the light one, without touching the EQ
        self.assertEqual(self.ui.evaluate("getComputedStyle(document.getElementById('clock')).color"),'rgb(29, 29, 31)')
        self.ui.locator('#theme-dark').click()
        for button in self.ui.locator('button.nav').all(): self.assertEqual(button.locator('svg.ico').count(),1)
        cover=self.ui.locator('#cover-art')
        self.assertEqual(cover.get_attribute('src'),'assets/no-cover.svg')
        self.assertEqual(cover.evaluate('e => e.naturalWidth'),720)
        # Dual Colour: with every band at the same level the wave is full in the middle and ends on the line.
        top=self.ui.evaluate("""() => new Promise(done => { AirTizenViz.setStyle('dual'); AirTizenViz.show(true); let n=0;
            const t=setInterval(() => { AirTizenViz.show(true); /* the app stops it under the menu */ AirTizenViz.levels('m'.repeat(32)); n++;
              const c=document.getElementById('viz'), x=c.getContext('2d'), rows=p => { const d=x.getImageData(p,0,1,c.height).data; let k=0; for(let i=3;i<d.length;i+=4) if(d[i]>20) k++; return k; };
              const r=[rows(1),rows(100),rows(205),rows(310),rows(408)]; if(r[2]<=15 && n<400) return; /* a busy computer draws later */ clearInterval(t); AirTizenViz.show(false); AirTizenViz.setStyle('elegant'); done(r); },30); })""")
        self.assertTrue(min(top[1:4])>15,top); self.assertTrue(max(top[0],top[4])<8,top)

    def test_analog_vu_fits_now_playing(self):
        """Analog VU: the cover above an amplifier front with two meters."""
        with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
            data=json.load(response)
        data['status'].update(connected=True,device='iPhone',audio='playing',codec='ALAC',rate='44100')
        data['nowPlaying']={'title':'Track','artist':'Artist','album':'Album','artwork':0,'positionSamples':44100*60,'durationSamples':44100*200}
        self.page.route('http://127.0.0.1:45110/status*',lambda route:route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'null'},body=json.dumps(data)))
        self.open_panel('#settings-action')
        self.ui.locator('#style-vu').click()
        expect(self.ui.locator('#style-vu')).to_have_attribute('aria-pressed','true')
        self.ui.locator('[data-action="meter"]').click()
        self.page.mouse.click(1910,1070)
        expect(self.ui.locator('#sidebar')).to_have_attribute('aria-hidden','true')
        expect(self.ui.locator('#now')).to_be_visible()
        expect(self.ui.locator('#viz-amp')).to_be_visible()
        expect(self.ui.locator('#viz')).to_be_hidden()
        # Levels with left louder than right: the left needle swings further.
        # From rest to a steady tone: many small positions, and the compositor moves the needle between them.
        swing=self.ui.evaluate("""() => new Promise(done => { const line='N'.repeat(32), out=[[],[]];
            [0,1].forEach(k => { const el=document.getElementById('vu-needle-'+k); new MutationObserver(() => out[k].push(parseFloat(el.style.transform.slice(7)))).observe(el,{attributes:true,attributeFilter:['style']}); });
            window.vuFeed=setInterval(() => AirTizenViz.levels(line+'|-5,-30,-160,-160,-260'),50); setTimeout(() => done(out),1500); })""")
        self.assertGreater(swing[0][-1],swing[1][-1]+0.3)
        way=[-0.8]+swing[0]; rise=way[-1]-way[0]; self.assertGreater(rise,0.8)
        self.assertGreaterEqual(len(swing[0]),6); self.assertLess(max(b-a for a,b in zip(way,way[1:])),0.65*rise,way)
        self.assertLess(max(way),way[-1]+0.05)  # a VU meter hardly overshoots
        self.assertEqual(self.ui.evaluate("getComputedStyle(document.getElementById('vu-needle-0')).transitionDuration"),'0.09s')
        expect(self.ui.locator('#vu-peak-0')).to_have_text('L -0.5'); expect(self.ui.locator('#vu-peak-0')).to_have_class('clip')
        # Only the needles move: the amplifier itself is not drawn again.
        self.ui.evaluate("() => { const p=CanvasRenderingContext2D.prototype, d=p.drawImage; window.vuDraws=0; p.drawImage=function(){ window.vuDraws++; return d.apply(this,arguments); }; }")
        self.ui.wait_for_timeout(300); self.assertEqual(self.ui.evaluate('window.vuDraws'),0)
        self.ui.evaluate('clearInterval(window.vuFeed)')
        amp=self.ui.locator('#viz-amp').bounding_box(); art=self.ui.locator('.art-wrap').bounding_box()
        self.assertEqual((round(amp['width']),round(amp['height'])),(760,380))
        self.assertAlmostEqual(art['y']+art['height'],amp['y']+24,delta=1)  # the cover's foot is hidden in the slot
        self.assertTrue(self.ui.evaluate("document.fonts.check('14px Dial') && Array.from(document.fonts).some(f => f.family==='Dial' && f.status==='loaded')"))
        # Each needle turns on a pivot below the middle of its window, under the glass.
        for k in (0,1):
            window=self.ui.locator('#vu-%d'%k).bounding_box()
            origin=self.ui.evaluate("k => { const e=document.getElementById('vu-needle-'+k), o=getComputedStyle(e).transformOrigin.split(' ').map(parseFloat); return [e.offsetLeft+o[0],e.offsetTop+o[1]]; }",k)
            self.assertEqual(origin,[window['width']/2,164])
            self.assertEqual(self.ui.locator('#vu-glass-%d'%k).bounding_box(),window)
        # The dials are smoked glass: neither opaque nor clear.
        alpha=self.ui.evaluate("document.getElementById('viz-amp').getContext('2d').getImageData(100,180,1,1).data[3]")
        self.assertTrue(70<alpha<200,alpha)
        # The output meter stays switchable in this style too.
        expect(self.ui.locator('#out-meter')).to_be_visible()
        # Badges wrap onto rows that never touch.
        boxes=[b.bounding_box() for b in self.ui.locator('.badges .badge:visible').all()]
        for i,p in enumerate(boxes):
            for q in boxes[i+1:]:
                apart=p['x']+p['width']<=q['x'] or q['x']+q['width']<=p['x'] or p['y']+p['height']<=q['y'] or q['y']+q['height']<=p['y']
                self.assertTrue(apart,(p,q))
        self.ui.evaluate("document.querySelector('[data-action=\"meter\"]').click()")
        expect(self.ui.locator('#out-meter')).to_be_hidden()  # off: the VU is the meter
        self.assertLessEqual(amp['y']+amp['height'],1080); self.assertLessEqual(amp['x']+amp['width'],self.ui.locator('.music-copy').bounding_box()['x'])
        self.ui.wait_for_timeout(1500)

    def test_now_playing_progress_moves_smoothly(self):
        with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
            data=json.load(response)
        data['status'].update(connected=True,device='iPhone',audio='playing',codec='ALAC',rate='44100')
        data['nowPlaying']={'title':'Track','artist':'Artist','album':'Album','artwork':0,'positionSamples':44100*60,'durationSamples':44100*200}
        self.page.route('http://127.0.0.1:45110/status*',lambda route:route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'null'},body=json.dumps(data)))
        expect(self.ui.locator('#now')).to_be_visible()
        self.ui.wait_for_timeout(300)
        samples=self.ui.evaluate("""() => new Promise(done => { const out=[]; const bar=document.getElementById('progress-fill');
            (function take(){ out.push(1+new DOMMatrix(getComputedStyle(bar).transform).m41/820); if(out.length<25) setTimeout(take,80); else done(out); })(); })""")
        steps=[b-a for a,b in zip(samples,samples[1:])]
        self.assertTrue(all(step>=-1e-6 for step in steps),steps)
        # Thirty steps per second: every 80 ms sample has moved, never a visible jump.
        self.assertGreaterEqual(sum(1 for step in steps if step>0),22,steps)
        self.assertLess(max(steps),0.0025,steps)
        self.assertAlmostEqual(samples[-1],0.3+2/200,delta=0.01)
        self.assertRegex(self.ui.locator('#time-elapsed').inner_text(),r'^1:0[0-3]$')
        # The played window and its wave counter-slide: the wave stays in place.
        offset=self.ui.evaluate("""() => new DOMMatrix(getComputedStyle(document.getElementById('progress-fill')).transform).m41+
            new DOMMatrix(getComputedStyle(document.getElementById('wave-hold')).transform).m41""")
        self.assertAlmostEqual(offset,0,delta=2)
        self.assertIn('playing-now',self.ui.locator('#progress').get_attribute('class'))
        # A status update with the same position must not move the bar back.
        before=self.ui.evaluate("1+new DOMMatrix(getComputedStyle(document.getElementById('progress-fill')).transform).m41/820")
        self.ui.wait_for_timeout(1500)
        after=self.ui.evaluate("1+new DOMMatrix(getComputedStyle(document.getElementById('progress-fill')).transform).m41/820")
        self.assertGreater(after,before)
        # Pause freezes the bar where it is.
        data['status']['audio']='idle'
        self.ui.wait_for_timeout(1800)
        frozen=self.ui.evaluate("1+new DOMMatrix(getComputedStyle(document.getElementById('progress-fill')).transform).m41/820")
        self.ui.wait_for_timeout(500)
        self.assertAlmostEqual(self.ui.evaluate("1+new DOMMatrix(getComputedStyle(document.getElementById('progress-fill')).transform).m41/820"),frozen,places=4)

    def direct_video(self, version):
        """The page on a TV of this Tizen version, with a stand-in for the native module."""
        with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
            data=json.load(response)
        data['status'].update(connected=False,device='iPhone',audio='idle',codec='AAC-ELD')
        data['video']['mime']=''
        self.page.route('http://127.0.0.1:45110/status*',lambda route:route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'null'},body=json.dumps(data)))
        self.page.add_init_script("window.tizen={systeminfo:{getCapability:function(){return '%s';}}};" % version)
        self.page.set_content('<iframe name="tv" sandbox="allow-scripts" style="width:1920px;height:1080px;border:0" src="http://127.0.0.1:'+str(self.server.server_port)+'/index.html"></iframe>')
        self.ui=self.page.frame(name='tv')
        self.ui.get_by_role('heading',name='Receiver test mode').wait_for()
        self.ui.evaluate("""() => { AirTizenVideo.stop();
            const box=document.createElement('div'),embed=document.createElement('embed');box.id='receiver-module';box.style.width='1px';box.appendChild(embed);document.body.appendChild(box);
            embed.postMessage=function(){};AirTizenEmbedded.phase='loaded';AirTizenVideo.start();
            window.native=function(state,frames,backend){embed.dispatchEvent(new MessageEvent('message',{data:JSON.stringify({type:'airtizen-native-video',state:state,frames:frames,code:0,backend:backend})}));}; }""")
        return data

    def test_now_playing_waits_for_the_first_picture(self):
        data=self.direct_video('3.0'); now=self.ui.locator('#now'); module=self.ui.locator('#receiver-module')
        self.assertFalse(self.ui.evaluate('AirTizenPlatform.softwareVideo'))
        # Mirroring: home stays up until the picture; the plugin is untouched before it.
        data['status']['connected']=True; data['video']['mime']='video/mp4'
        expect(self.ui.locator('#connection-state')).to_have_text('Connected')
        self.ui.evaluate("native('initializing',0);native('waiting',0)")
        self.ui.wait_for_timeout(1000)
        expect(now).to_be_hidden(); expect(module).to_have_css('width','1px')
        self.ui.evaluate("native('playing',1)")
        expect(module).to_have_css('width','1920px'); expect(now).to_be_hidden()
        # Picture in front of the page, as ever: nothing of the Tizen 2.4 hardware plane.
        expect(module).to_have_css('z-index','5')
        self.assertEqual(self.ui.evaluate("[document.documentElement.className,document.getElementById('backdrop').style.zIndex,/es-video/.test(document.body.className)]"),['','',False])
        self.ui.evaluate("native('parked',1)")
        expect(module).to_have_css('left','-1920px')
        # Music comes up at once, also in the same session, and stays through a pause.
        data['video']['mime']=''; data['status'].update(audio='playing',codec='ALAC')
        expect(now).to_be_visible(timeout=2500)
        data['status']['audio']='idle'; self.ui.wait_for_timeout(1500)
        expect(now).to_be_visible()
        # A sender that sends nothing gets it after five seconds.
        data['status']['connected']=False; expect(now).to_be_hidden()
        data['status']['connected']=True
        self.ui.wait_for_timeout(3000); expect(now).to_be_hidden()
        expect(now).to_be_visible(timeout=5000)

    def test_pushed_status_does_not_skip_the_discovery_restore(self):
        self.assertEqual(self.ui.evaluate("""() => new Promise(done => { const b=AirTizenBridge;
            b.discoveryRestoreAttempted=false; b.fresh=false; b.pushAt=Date.now(); b.cachedAt=Date.now(); b.cached=b.cached||{ok:true,status:{}};
            b.status(function(){ done(b.discoveryRestoreAttempted); }); })"""),True)

    def test_tizen_2_4_hardware_plane_behind_the_page(self):
        data=self.direct_video('2.4'); module=self.ui.locator('#receiver-module')
        shows=lambda: self.ui.evaluate("getComputedStyle(document.body).backgroundColor==='rgba(0, 0, 0, 0)' && [].every.call(document.querySelectorAll('#backdrop *,#home,#topbar,#shell>footer'),function(e){return getComputedStyle(e).visibility==='hidden';})")
        data['status']['connected']=True; data['video']['mime']='video/mp4'
        expect(self.ui.locator('#connection-state')).to_have_text('Connected')
        self.ui.evaluate("document.getElementById('shell').querySelector('#backdrop').classList.add('has-art');native('initializing',0,'esplayer')")
        expect(module).to_have_css('width','1920px'); self.assertFalse(shows())
        self.ui.evaluate("native('playing',1,'esplayer')")
        self.ui.wait_for_timeout(1500)
        self.assertTrue(shows()); expect(module).to_have_css('z-index','0')
        # The menu stays usable in front of the picture.
        self.ui.locator('#menu-button').evaluate('e=>e.click()')
        expect(self.ui.locator('#sidebar')).to_be_visible()
        self.ui.evaluate("native('idle',0,'esplayer')")
        self.assertFalse(shows())
        # Reopening the hardware player keeps the picture on its plane.
        self.ui.evaluate("native('playing',2,'esplayer');native('es-rebuild',2,'esplayer')")
        self.assertTrue(shows()); self.assertEqual(self.ui.evaluate('AirTizenVideo.debugSnapshot().mode'),'samsung-esplayer')
        # A failure hands over to the software decoder, in front of the page.
        self.ui.evaluate("native('es-error',0,'esplayer')")
        self.assertEqual(self.ui.evaluate('AirTizenVideo.debugSnapshot().esFallbackCode'),0)
        self.assertFalse(shows()); expect(module).to_have_css('left','-1920px')
        self.ui.evaluate("native('playing',1)")
        expect(module).to_have_css('left','0px'); expect(module).to_have_css('z-index','5')
        self.assertEqual(self.ui.evaluate('AirTizenVideo.debugSnapshot().mode'),'direct-ppapi')

    def test_mirroring_delay_and_compatible_player(self):
        data=self.direct_video('3.0'); data['video']['available']=False
        self.ui.evaluate("window.sent=[];document.querySelector('#receiver-module embed').postMessage=function(v){sent.push(v);}")
        self.open_panel('#nav-receiver')
        expect(self.ui.locator('#mirror-down')).to_be_disabled()
        for _ in range(3): self.ui.locator('#mirror-up').click()
        self.ui.locator('#mirror-down').click()
        expect(self.ui.locator('#mirror-value')).to_have_text('Picture delay: 100 ms')
        self.assertEqual(self.ui.evaluate("sent.filter(function(v){return /delay/.test(v);})"),['airtizen-video-delay-'+n for n in ('50','100','150','100')])
        # The other player, and back: the delay is sent again with the direct one.
        self.ui.locator('#mirror-player').click()
        expect(self.ui.locator('#mirror-player')).to_have_text('Mirroring player: Compatible')
        self.assertEqual(self.ui.evaluate('[AirTizenVideo.debugSnapshot().mode,sent[sent.length-1]]'),['native-hls-fallback','airtizen-video-off'])
        # A photo stays on screen until the next stream can be opened.
        self.page.route('**/video/live.m3u8*',lambda route:None) # loads for ever: Chrome has no such player
        generation=lambda: self.ui.evaluate('AirTizenVideo.debugSnapshot().fallback.generation')
        active=lambda: self.ui.evaluate('AirTizenVideo.isActive()')
        data['status']['connected']=True; data['video'].update(available=True,generation=5,latest=20)
        for _ in range(40):
            if generation()==5: break
            self.ui.wait_for_timeout(50)
        self.ui.evaluate("document.getElementById('mirror-video').dispatchEvent(new Event('playing'))")
        self.assertTrue(active())
        data['video'].update(available=False,latest=0); self.ui.wait_for_timeout(700)
        self.assertTrue(active()); expect(self.ui.locator('#video-overlay')).to_be_visible()
        data['video'].update(available=True,generation=7,latest=3); self.ui.wait_for_timeout(700)
        self.assertEqual([active(),generation()],[True,5])
        data['video']['latest']=15; self.ui.wait_for_timeout(700)
        self.assertEqual([active(),generation()],[True,7])
        # The sender left: nothing is held.
        data['status']['connected']=False; data['video']['available']=False; self.ui.wait_for_timeout(700)
        self.assertEqual([active(),generation()],[False,-1])
        self.ui.evaluate('sent.length=0'); self.ui.locator('#mirror-player').click()
        self.assertEqual(self.ui.evaluate("sent.filter(function(v){return /delay|on$/.test(v);})"),['airtizen-video-delay-100','airtizen-video-on'])
        self.ui.locator('#mirror-value').click(); expect(self.ui.locator('#mirror-value')).to_have_text('Picture delay: 0 ms')

    def test_tizen_2_4_shows_the_plugin_before_the_first_picture(self):
        data=self.direct_video('2.4'); module=self.ui.locator('#receiver-module')
        self.assertTrue(self.ui.evaluate('AirTizenPlatform.softwareVideo'))
        data['status']['connected']=True; data['video']['mime']='video/mp4'
        expect(self.ui.locator('#connection-state')).to_have_text('Connected')
        self.ui.evaluate("native('initializing',0)")
        expect(module).to_have_css('width','1920px')
        self.ui.evaluate("native('error',0)")
        # The restart waits until the sender has left.
        self.ui.wait_for_timeout(1500); expect(module).to_have_count(1)
        self.assertEqual(self.ui.evaluate('AirTizenVideo.debugSnapshot().mode'),'native-hls-fallback')
        expect(self.ui.locator('#now')).to_be_visible()

    def playing_state(self, **audio):
        with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
            data=json.load(response)
        data['status'].update(connected=True,device='iPhone',audio='playing',codec='ALAC',rate='44100')
        data['nowPlaying']={'title':'Track','artist':'Artist','album':'Album','artwork':0,'positionSamples':44100*10,'durationSamples':44100*200}
        data['audio'].update(audio)
        return data

    def test_styles_visualizers_and_light_appearance(self):
        data=self.playing_state()
        self.page.route('http://127.0.0.1:45110/status*',lambda route:route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'null'},body=json.dumps(data)))
        expect(self.ui.locator('#now')).to_be_visible()
        expect(self.ui.locator('#duration-badge')).to_have_text('3:20')
        lit="(id) => { const c=document.getElementById(id), d=c.getContext('2d').getImageData(0,0,c.width,c.height).data; let n=0; for(let i=3;i<d.length;i+=4) if(d[i]) n++; return n; }"
        for style,canvas in (('bars','viz'),('dual','viz'),('vinyl','viz-ring')):
            self.open_panel('#settings-action')
            self.assertIn('menu-open',self.ui.locator('body').get_attribute('class'))  # the screen behind dims
            self.ui.locator('#style-'+style).click()
            expect(self.ui.locator('#style-'+style)).to_have_attribute('aria-pressed','true')
            self.ui.locator('#scrim').click(position={'x':1910,'y':1070})
            self.assertNotIn('menu-open',self.ui.locator('body').get_attribute('class'))
            self.ui.evaluate("AirTizenViz.levels('o'.repeat(32))")
            self.ui.wait_for_timeout(250)
            self.assertGreater(self.ui.evaluate(lit,canvas),500,style)
        expect(self.ui.locator('#vinyl')).to_be_visible();expect(self.ui.locator('.art-wrap')).to_be_hidden()
        self.open_panel('#settings-action');self.ui.locator('#theme-light').click()
        self.assertIn('light',self.ui.locator('body').get_attribute('class').split())
        self.ui.locator('#style-elegant').click()
        self.ui.locator('#scrim').click(position={'x':1910,'y':1070})  # an open panel hides the layout
        expect(self.ui.locator('.art-wrap')).to_be_visible()
        expect(self.ui.locator('#viz')).to_be_hidden();expect(self.ui.locator('#vinyl')).to_be_hidden()
        self.open_panel('#settings-action');self.ui.locator('#style-expand').click()  # record beside the cover, wave progress, no visualizer
        self.ui.locator('#scrim').click(position={'x':1910,'y':1070})  # an open panel hides the layout
        expect(self.ui.locator('#vinyl')).to_be_visible();expect(self.ui.locator('.art-wrap')).to_be_visible()
        self.assertGreater(self.ui.evaluate(lit,'vinyl-disc'),200000)  # the record is drawn, at its size here
        self.assertEqual(self.ui.evaluate("document.getElementById('vinyl-disc').width"),540)
        expect(self.ui.locator('#viz')).to_be_hidden();expect(self.ui.locator('.progress')).to_be_visible()
        expect(self.ui.locator('#out-meter')).to_be_hidden()  # optional, off by default
        self.open_panel('#settings-action')
        self.ui.locator('#meter-toggle').click()
        expect(self.ui.locator('#meter-toggle')).to_have_attribute('aria-pressed','true')
        self.ui.locator('#scrim').click(position={'x':1910,'y':1070})
        expect(self.ui.locator('#out-meter')).to_be_visible()
        self.ui.evaluate("AirTizenViz.levels('o'.repeat(32)+'|-128,-140,-180')")
        expect(self.ui.locator('#out-meter-db')).to_have_text('-12.8 dBFS')
        self.assertNotIn('clip',self.ui.locator('#out-meter-db').get_attribute('class'))
        self.ui.evaluate("AirTizenViz.levels('o'.repeat(32)+'|0,-30,-60')")  # full scale: red
        expect(self.ui.locator('#out-meter-db')).to_have_class('clip');expect(self.ui.locator('#out-meter-l')).to_have_class('clip')
        self.ui.evaluate("AirTizenViz.levels('0'.repeat(32))")
        self.ui.wait_for_timeout(1100);self.ui.evaluate("AirTizenViz.levels('0'.repeat(32))")
        expect(self.ui.locator('#out-meter-db')).to_have_text('–')
        expect(self.ui.locator('#eq-badge')).not_to_have_class('accent')

    def test_transport_drives_sender_and_volume_indicator(self):
        data=self.playing_state(volumeDb=-15.0,volumeVersion=0)  # the receiver's initial version
        data['remote']={'available':True}
        sent=[]
        def route(route):
            url=route.request.url
            if '/remote/' in url:
                sent.append(url.rsplit('/',1)[1])
                route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'null'},body='{"ok":true}');return
            route.fulfill(status=200,content_type='application/json',headers={'Access-Control-Allow-Origin':'null'},body=json.dumps(data))
        self.page.route('http://127.0.0.1:45110/**',route)
        expect(self.ui.locator('#np-controls')).to_be_visible()
        expect(self.ui.locator('#np-play')).to_have_class(re.compile('is-playing'))
        # Remote keys: Right from the menu button lands on Play; Left/Right walk the row.
        self.ui.locator('#hero-status').click(force=True) if self.ui.locator('#hero-status').is_visible() else self.ui.locator('#track-title').click()
        self.ui.locator('#menu-button').focus();self.page.keyboard.press('ArrowRight')
        self.assertEqual(self.focused(),'np-play')
        self.page.keyboard.press('Enter')
        expect(self.ui.locator('#np-play')).not_to_have_class(re.compile('is-playing'))  # optimistic flip
        self.page.keyboard.press('ArrowRight');self.assertEqual(self.focused(),'np-next');self.page.keyboard.press('Enter')
        self.page.keyboard.press('ArrowLeft');self.page.keyboard.press('ArrowLeft');self.assertEqual(self.focused(),'np-prev');self.page.keyboard.press('Enter')
        self.page.keyboard.press('ArrowLeft');self.assertEqual(self.focused(),'menu-button')
        # Hardware media keys (MediaTrackNext = 10233) work from anywhere on Now Playing.
        self.ui.evaluate("document.dispatchEvent(new KeyboardEvent('keydown',{keyCode:10233,bubbles:true}))")
        for _ in range(40):
            if len(sent)>=4:break
            self.page.wait_for_timeout(50)
        self.assertEqual(sent,['playpause','nextitem','previtem','nextitem'])
        # Volume change from the phone: the indicator appears with the level, then hides.
        hud=self.ui.locator('#volume-hud')
        self.assertNotIn('show',hud.get_attribute('class') or '')  # not on first sight
        data['audio'].update(volumeDb=-7.5,volumeVersion=2)
        expect(hud).to_have_class(re.compile('show'),timeout=4000)
        self.ui.wait_for_timeout(300)
        scale=self.ui.evaluate("new DOMMatrix(getComputedStyle(document.getElementById('volume-fill')).transform).a")
        self.assertAlmostEqual(scale,0.75,places=2)
        expect(hud).not_to_have_class(re.compile('show'),timeout=4000)
        data['audio'].update(volumeDb=-144.0,volumeVersion=3)
        expect(hud).to_have_class(re.compile('muted'),timeout=4000)
        # Without a remote-control identity the transport stays hidden.
        data['remote']={'available':False}
        expect(self.ui.locator('#np-controls')).to_be_hidden(timeout=4000)

    def test_pushed_status_replaces_polling(self):
        calls=[]
        # The UI's status poll (the host-only MSE video player polls separately).
        self.page.on('request',lambda request: calls.append(request.url) if '/status?lite=1' in request.url else None)
        state=self.playing_state(volumeDb=0.0,volumeVersion=0)
        state['nowPlaying']['title']='Pushed track'
        text=json.dumps(state)
        # The receiver module pushes a document, then heartbeats while nothing changes.
        self.ui.evaluate("t => AirTizenBridge.push(t)",text)
        expect(self.ui.locator('#track-title')).to_have_text('Pushed track',timeout=1000)
        calls.clear()
        for _ in range(8):
            self.ui.evaluate("AirTizenBridge.push(null)");self.page.wait_for_timeout(400)
        self.assertEqual(calls,[])  # no HTTP polling while the push channel is alive
        self.page.wait_for_timeout(6500)  # heartbeat lost: HTTP polling resumes (safety net, <= 4 s + 1.5 s)
        self.assertTrue(calls)

    def test_rename_receiver_from_settings(self):
        origin='http://127.0.0.1:'+str(self.server.server_port)
        def proxy(route):
            response=route.fetch(headers=dict(route.request.headers,origin='null'))
            route.fulfill(response=response,headers=dict(response.headers,**{'access-control-allow-origin':origin}))
        self.page.route('http://127.0.0.1:45110/**',proxy)
        self.page.goto(origin+'/index.html')
        expect(self.page.get_by_role('heading',name='Receiver test mode')).to_be_visible()
        try:
            self.page.locator('#menu-button').click();self.page.locator('#nav-receiver').click()
            field=self.page.locator('#receiver-name-input')
            expect(field).to_have_value(re.compile('.+'))
            field.fill('Bad.Name');self.page.locator('#rename-action').click()
            expect(self.page.locator('#rename-note')).to_contain_text('without dots')
            field.fill('Nappali TV');self.page.locator('#rename-action').click()
            expect(self.page.locator('#rename-note')).to_contain_text('Saved')
            self.assertEqual(self.page.evaluate("localStorage.getItem('airtizen.receiverName')"),'Nappali TV')
            with urllib.request.urlopen('http://127.0.0.1:45110/status') as response:
                self.assertEqual(json.load(response)['receiverName'],'Nappali TV')
            expect(self.page.locator('#receiver-name')).to_have_text('Nappali TV')
            # The TV keyboard owns Enter/caret keys inside the field.
            field.focus();self.page.keyboard.press('ArrowLeft');self.assertEqual(self.page.evaluate('document.activeElement.id'),'receiver-name-input')
        finally:
            request=urllib.request.Request('http://127.0.0.1:45110/name/AirTizen%20TV',method='POST',headers={'X-AirTizen-Control':'1'})
            urllib.request.urlopen(request,timeout=3).close()
            self.page.evaluate("localStorage.removeItem('airtizen.receiverName')")

    def test_control_error_reason_is_visible_without_response_secrets(self):
        endpoint='http://127.0.0.1:45110/start'
        def reject(route):
            route.fulfill(status=403,headers={'Access-Control-Allow-Origin':'null'},
                          content_type='application/json',body='{"ok":false,"error":"invalid_origin","token":"never-log-me"}')
        self.page.route(endpoint,reject)
        status=self.ui.evaluate('''() => new Promise(resolve => AirTizenBridge.status(resolve))''')
        self.assertEqual(status['log'],'')  # Developer mode off: nothing is logged
        self.ui.evaluate('AirTizenBridge.logging(true)')
        result=self.ui.evaluate('''() => new Promise(resolve => AirTizenBridge.start(resolve))''')
        self.assertEqual(result['error'],'runtime HTTP 403 (invalid_origin)')
        status=self.ui.evaluate('''() => new Promise(resolve => AirTizenBridge.status(resolve))''')
        self.assertIn('start failed: runtime HTTP 403 (invalid_origin)',status['log'])
        self.assertNotIn('never-log-me',status['log'])
        self.ui.evaluate('AirTizenBridge.logging(false)')
        self.page.unroute(endpoint,reject)
        self.page.route(endpoint,lambda route: route.fulfill(status=503,
            headers={'Access-Control-Allow-Origin':'null'},content_type='application/json',
            body='{"ok":true,"status":{"lastError":"mdns_bind_5353_failed_errno_98"}}'))
        result=self.ui.evaluate('''() => new Promise(resolve => AirTizenBridge.start(resolve))''')
        self.assertEqual(result['error'],'runtime HTTP 503 (mdns_bind_5353_failed_errno_98)')

if __name__=='__main__':
    unittest.main(verbosity=2)
