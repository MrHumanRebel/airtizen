#!/usr/bin/env python3
"""Real process/socket integration checks; no Apple-device claims."""
import concurrent.futures
import base64
import hashlib
import http.client as httpclient
from http.client import HTTPConnection
import json
import os
from pathlib import Path
import plistlib
import socket
import ssl
import secrets
import struct
import subprocess
import tempfile
import time
import unittest
import urllib.error
import urllib.request
from cryptography.hazmat.primitives.asymmetric import ed25519, x25519
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

ROOT = Path(__file__).resolve().parents[1]
BINARY = Path(os.environ.get('AIRTIZEN_BINARY', ROOT / 'native/build/airtizen_runtime'))
BASE = 'http://127.0.0.1:45110'
NAME = 'Test "Receiver" \\ TV'


def http(path='/status', method='GET', headers=None):
    request = urllib.request.Request(BASE + path, method=method, headers=headers or {})
    try:
        with urllib.request.urlopen(request, timeout=5) as response:
            return response.status, json.load(response)
    except urllib.error.HTTPError as error:
        return error.code, json.load(error)


def wire(request, fragment=False):
    with socket.create_connection(('127.0.0.1', 45110), timeout=4) as sock:
        if fragment:
            for chunk in [request[:3], request[3:17], request[17:]]:
                sock.sendall(chunk)
                time.sleep(.02)
        else:
            sock.sendall(request)
        data = b''
        while True:
            try:
                block = sock.recv(16384)
            except ConnectionResetError:
                if data:
                    break
                raise
            if not block:
                break
            data += block
        return data


def rtsp(method, path='*', body=b'', headers=None):
    with socket.create_connection(('127.0.0.1', 5000), timeout=4) as sock:
        fields = {'CSeq': '1', 'Content-Length': str(len(body))}
        fields.update(headers or {})
        request = f'{method} {path} RTSP/1.0\r\n' + ''.join(f'{k}: {v}\r\n' for k,v in fields.items()) + '\r\n'
        sock.sendall(request.encode() + body)
        data = b''
        while b'\r\n\r\n' not in data:
            block = sock.recv(8192)
            if not block:
                break
            data += block
        if b'\r\n\r\n' in data:
            header,body=data.split(b'\r\n\r\n',1)
            fields=dict(line.split(b': ',1) for line in header.split(b'\r\n')[1:])
            length=int(fields.get(b'Content-Length',b'0'))
            while len(body)<length:
                chunk=sock.recv(length-len(body))
                if not chunk: raise AssertionError('Truncated RTSP body')
                body+=chunk
            data=header+b'\r\n\r\n'+body
        return data


class Runtime(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Refuse to test someone else's service or mask a startup failure.
        for port in (5000, 45110):
            with socket.socket() as sock:
                sock.settimeout(.3)
                if sock.connect_ex(('127.0.0.1', port)) == 0:
                    raise RuntimeError(f'Port {port} is occupied; stop the owned development runtime first')
        cls.log = tempfile.TemporaryFile()
        cls.process = subprocess.Popen([str(BINARY), NAME], stdout=cls.log, stderr=cls.log)
        for _ in range(60):
            if cls.process.poll() is not None:
                cls.log.seek(0)
                raise RuntimeError(cls.log.read().decode(errors='replace'))
            try:
                if http()[0] == 200:
                    # Logs exist only in Developer mode: turn it on, restart to log startup.
                    control = {'X-AirTizen-Control': '1'}
                    assert http('/status')[1]['logs'] == []
                    assert http('/logging/1', 'POST', control)[0] == 200
                    assert http('/logging/2', 'POST', control)[0] == 404
                    http('/stop', 'POST', control); http('/start', 'POST', control)
                    return
            except (OSError, urllib.error.URLError):
                pass
            time.sleep(.1)
        cls.process.terminate()
        cls.process.wait(timeout=5)
        raise RuntimeError('Runtime never became healthy')

    @classmethod
    def tearDownClass(cls):
        cls.process.terminate()
        cls.process.wait(timeout=5)
        cls.log.close()
        if cls.process.returncode != 0:
            raise AssertionError(f'Runtime exited with {cls.process.returncode}')

    def test_phone_remote_lan_interface(self):
        """Phones reach the TV page's controls over HTTPS on the LAN port, with the pairing token only."""
        control={'X-AirTizen-Control':'1'}; token='0123456789abcdef0123456789abcdef'; remote={'X-AirTizen-Remote':token}
        tls={}
        def call(port,path,method='GET',headers=None,body=None):
            if port==45111:
                connection=httpclient.HTTPSConnection(tls['address'],45111,timeout=5,context=tls['context'])
                try:
                    connection.request(method,path,body=body,headers=headers or {}); response=connection.getresponse()
                    return response.status,response.read(),dict(response.headers)
                finally: connection.close()
            request=urllib.request.Request(f'http://127.0.0.1:{port}{path}',data=body,method=method,headers=headers or {})
            try:
                with urllib.request.urlopen(request,timeout=3) as response:
                    return response.status,response.read(),dict(response.headers)
            except urllib.error.HTTPError as error:
                return error.code,error.read(),dict(error.headers)
        try:
            # The local CA: made once, kept by the page, the same when sent back; unusable input makes a new one.
            code,body,_=call(45110,'/phone/tls','POST',control,b'')
            bundle=json.loads(body)['bundle']; self.assertEqual(code,200)
            self.assertIn('-----BEGIN EC PRIVATE KEY-----',bundle); self.assertIn('-----BEGIN CERTIFICATE-----',bundle)
            self.assertEqual(json.loads(call(45110,'/phone/tls','POST',control,bundle.encode())[1])['bundle'],bundle)
            self.assertNotEqual(json.loads(call(45110,'/phone/tls','POST',control,b'garbage')[1])['bundle'],bundle)
            bundle=json.loads(call(45110,'/phone/tls','POST',control,bundle.encode())[1])['bundle']
            self.assertEqual(call(45110,'/phone/tls','POST',None,bundle.encode())[0],403)
            ca=bundle[bundle.index('-----BEGIN CERTIFICATE-----'):]
            # Valid for 20 years; a kept CA that has expired (3.0.0 on the TV: in 1910) or is about to is replaced.
            dates=lambda pem: subprocess.run(['openssl','x509','-noout','-enddate'],input=pem.encode(),capture_output=True,check=True).stdout
            end=str(time.gmtime().tm_year+20).encode(); self.assertIn(end,dates(ca))
            short=subprocess.run(['openssl','req','-x509','-newkey','ec','-pkeyopt','ec_paramgen_curve:prime256v1','-nodes','-days','1','-subj','/CN=AirTizen local CA/O=AirTizen','-keyout','-','-out','-'],capture_output=True,check=True).stdout
            self.assertIn(end,dates(json.loads(call(45110,'/phone/tls','POST',control,short)[1])['bundle'].split('-----END EC PRIVATE KEY-----')[1]))
            self.assertEqual(json.loads(call(45110,'/phone/tls','POST',control,bundle.encode())[1])['bundle'],bundle)
            self.assertEqual(call(45110,'/phone/page','POST',control,b'<!doctype html><title>Remote</title>')[0],200)
            self.assertEqual(call(45110,'/phone/token/xyz','POST',control)[0],400)
            code,body,_=call(45110,'/phone/token/'+token,'POST',control)
            info=json.loads(body)
            self.assertEqual((code,info['port'],info['lan'],info['scheme']),(200,45111,True,'https'))
            # The TV's certificate is for its LAN address and chains to the CA: full verification.
            tls['address']=info['address'] or '127.0.0.1'
            tls['context']=ssl.create_default_context(cadata=ca)
            if not info['address']: tls['context'].check_hostname=False
            self.assertEqual(call(45111,'/status')[0],401)
            code,body,headers=call(45111,'/phone')
            self.assertEqual((code,body),(200,b'<!doctype html><title>Remote</title>'))
            self.assertNotIn('Access-Control-Allow-Origin',headers)
            # One TLS connection carries several requests.
            connection=httpclient.HTTPSConnection(tls['address'],45111,timeout=5,context=tls['context'])
            for _ in range(3):
                connection.request('GET','/status',headers=remote); response=connection.getresponse()
                self.assertEqual((response.status,json.loads(response.read())['service']),(200,'running'))
            # Several phones with the same code at once, each holding its connection open.
            phones=[httpclient.HTTPSConnection(tls['address'],45111,timeout=5,context=tls['context']) for _ in range(6)]
            for _ in range(2):
                for phone in phones:
                    phone.request('GET','/status',headers=remote); response=phone.getresponse()
                    self.assertEqual(response.status,200); response.read()
            for phone in phones: phone.close()
            connection.close()
            # Plain HTTP: on to https, except the CA to install.
            plain=httpclient.HTTPConnection(tls['address'],45111,timeout=5); plain.request('GET','/phone'); response=plain.getresponse()
            self.assertEqual((response.status,response.getheader('Location')),(301,f"https://{tls['address']}:45111/phone")); plain.close()
            plain=httpclient.HTTPConnection(tls['address'],45111,timeout=5); plain.request('GET','/ca.crt'); response=plain.getresponse()
            self.assertEqual(response.getheader('Content-Type'),'application/x-x509-ca-cert')
            self.assertEqual(response.read(),ssl.PEM_cert_to_DER_cert(ca)); plain.close()
            self.assertEqual(call(45110,'/phone/token/'+token,'POST')[0],403)  # loopback still needs the app's header
            self.assertEqual(call(45111,'/status',headers={'X-AirTizen-Remote':'f'*32})[0],401)
            code,body,headers=call(45111,'/status',headers=remote)
            self.assertEqual((code,json.loads(body)['service']),(200,'running'))
            self.assertNotIn('Access-Control-Allow-Origin',headers)
            for path,method in (('/eq/1','POST'),('/stop','POST'),('/phone/pending','GET'),('/phone/page','POST'),('/phone/tls','POST'),('/snapcast/1','POST'),('/logging/1','POST'),('/mqtt','GET'),('/peq','POST')):
                self.assertEqual(call(45111,path,method,remote)[0],404,path)
            self.assertEqual(call(45111,'/phone/ui',headers=remote)[0],503)
            self.assertEqual(call(45110,'/phone/ui','POST',control,b'{"panels":[]}')[0],200)
            self.assertEqual(call(45111,'/phone/ui',headers=remote)[1],b'{"panels":[]}')
            self.assertEqual(call(45111,'/phone/click/eq-panel.3','POST',remote)[0],200)
            self.assertEqual(call(45111,'/phone/click/eq-panel.x','POST',remote)[0],400)
            for bad in ('eq.3.','tune.1.2.3.4.5','eq..3','eq.3.1234','eq.1234'):
                self.assertEqual(call(45111,'/phone/click/'+bad,'POST',remote)[0],400,bad)
            self.assertEqual(call(45111,'/phone/click/eq.31.240','POST',remote)[0],200)
            self.assertEqual(call(45111,'/phone/click/tune.30.140.0.1','POST',remote)[0],200)
            # The measured curves: from a paired phone only, and the TV takes them once.
            self.assertEqual(call(45111,'/phone/plot','POST',body=b'{"a":1}')[0],401)
            self.assertEqual(call(45111,'/phone/plot','POST',remote,b'x'*16385)[0],413)
            self.assertEqual(call(45111,'/phone/plot','POST',remote,b'{"a":1}')[0],200)
            self.assertEqual(call(45111,'/phone/plot','GET',remote)[0],404)
            self.assertEqual(call(45110,'/phone/plot',headers=control)[1],b'{"a":1}')
            self.assertEqual(call(45110,'/phone/plot',headers=control)[0],404)
            self.assertEqual(call(45111,'/phone/click/eq-panel.4','POST')[0],401)
            self.assertEqual(json.loads(call(45110,'/phone/pending',headers=control)[1]),{'clicks':['eq-panel.3','eq.31.240','tune.30.140.0.1'],'active':True,'code':info['code'],'plot':False})  # a phone just looked
            self.assertEqual(json.loads(call(45110,'/phone/pending',headers=control)[1]),{'clicks':[],'active':True,'code':info['code'],'plot':False})
            # A computer signs in with the 6-digit code for the same token; wrong codes lock sign-in.
            self.assertRegex(info['code'],r'^\d{6}$')
            code,body,_=call(45111,'/phone/login/'+info['code'],'POST')
            self.assertEqual((code,json.loads(body)),(200,{'ok':True,'token':token}))
            for bad in ('12345','1234567','abcdef'):
                self.assertEqual(call(45111,'/phone/login/'+bad,'POST')[0],403,bad)
            wrong='%06d'%((int(info['code'])+1)%1000000)
            self.assertEqual([call(45111,'/phone/login/'+wrong,'POST')[0] for _ in range(4)],[403]*4)
            code,body,_=call(45111,'/phone/login/'+wrong,'POST')
            self.assertEqual((code,json.loads(body)),(429,{'ok':False,'error':'try_later','seconds':30}))
            self.assertEqual(call(45111,'/phone/login/'+info['code'],'POST')[0],429)  # locked: even the right code waits
            fresh=json.loads(call(45110,'/phone/token/'+token,'POST',control)[1])['code']  # a restart: a new code, sign-in open again
            self.assertEqual(call(45111,'/phone/login/'+fresh,'POST')[0],200)
            try: too_big=call(45110,'/phone/ui','POST',control,b'x'*40000)[0]
            except ConnectionResetError: too_big=413  # the receiver may answer and close before the body is sent
            self.assertEqual(too_big,413)
            self.assertEqual(call(45110,'/status','POST',control,b'x')[0],413)
            self.assertEqual(call(45110,'/peq','POST',None,b'1,0')[0],403)
            self.assertEqual(call(45110,'/peq','POST',control,b'1,1,0,1000,60')[0],400)
            self.assertTrue(json.loads(call(45110,'/peq','POST',control,b'1,1,0,1000,60,141')[1])['ok'])
            self.assertEqual(call(45110,'/peq','POST',control,b'0,0')[0],200)
            # The plain interface itself is on loopback only.
            self.assertEqual(urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:45112/status',headers=remote),timeout=3).status,200)
        finally:
            call(45110,'/phone/token/0','POST',control)
        with self.assertRaises(OSError): call(45111,'/status',headers=remote)  # off: nothing listens on the LAN

    def test_snapcast_route(self):
        """Snapcast starts off; changing it needs the control header and a valid setting."""
        control={'X-AirTizen-Control':'1'}
        code,data=http('/snapcast')
        self.assertEqual((code,data['state']),(200,'off'))
        self.assertEqual(http('/snapcast/1','POST')[0],403)
        for bad in ('/snapcast/2','/snapcast/1,host.example','/snapcast/1,10.0.0.1:0','/snapcast/1,10.0.0.1:70000','/snapcast/1,999.1.1.1'):
            self.assertEqual(http(bad,'POST',control)[0],400,bad)
        code,data=http('/snapcast/0','POST',control)
        self.assertEqual((code,data['state']),(200,'off'))

    def test_audio_variant_route(self):
        """Dolby Digital packing for the TV's player: 0..2 only, with the app's header."""
        def post(path, headers=None):
            try:
                with urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:45110'+path,method='POST',headers=headers or {}),timeout=3) as r: return r.status
            except urllib.error.HTTPError as error: return error.code
        control={'X-AirTizen-Control':'1'}
        self.assertEqual(post('/audio/variant/1'),403)
        self.assertEqual(post('/audio/variant/3',control),404)
        self.assertEqual(post('/audio/variant/12',control),404)
        self.assertEqual(post('/audio/variant/2',control),200)
        self.assertEqual(post('/audio/variant/0',control),200)

    def test_mqtt_settings_route(self):
        """MQTT: settings in the body, validated; the state never shows the password."""
        def call(method, body=None, headers=None):
            request=urllib.request.Request('http://127.0.0.1:45110/mqtt',data=body,method=method,headers=headers or {})
            try:
                with urllib.request.urlopen(request,timeout=3) as r: return r.status, json.loads(r.read())
            except urllib.error.HTTPError as error: return error.code, None
            except (ConnectionResetError, BrokenPipeError): return 413, None  # refused before the body was read
        control={'X-AirTizen-Control':'1'}
        self.assertEqual(call('POST',b'0\n\n\n\n\n')[0],403)
        self.assertEqual(call('POST',b'1\nbroker.local\n1883\n\n\n',control)[0],400)
        self.assertEqual(call('POST',b'x'*600,control)[0],413)
        status,state=call('POST',b'1\n127.0.0.1\n1\nha\nhunter2\nhome/tv',control)
        self.assertEqual(status,200); self.assertNotIn('hunter2',json.dumps(state))
        self.assertEqual(state['broker'],'127.0.0.1:1'); self.assertEqual(state['base'],'home/tv')
        status,state=call('POST',b'0\n\n\n\n\n',control)
        self.assertEqual((status,state['state']),(200,'off'))

    def test_dlna_turns_off_and_on(self):
        """Protocols: DLNA off stops the renderer and frees its port; on starts it again."""
        def post(path):
            request=urllib.request.Request('http://127.0.0.1:45110'+path,method='POST',headers={'X-AirTizen-Control':'1'})
            with urllib.request.urlopen(request,timeout=5) as response: return json.loads(response.read())
        def listening():
            for candidate in range(49152,49168):
                try:
                    with urllib.request.urlopen(f'http://127.0.0.1:{candidate}/dlna/device.xml',timeout=2): return True
                except OSError: continue
            return False
        with self.assertRaises(urllib.error.HTTPError) as denied:
            urllib.request.urlopen(urllib.request.Request('http://127.0.0.1:45110/dlna/0',method='POST'),timeout=3)
        self.assertEqual(denied.exception.code,403)
        try:
            off=post('/dlna/0')
            self.assertEqual(off['protocols']['dlna'],{'enabled':False,'running':False})
            self.assertEqual(off['service'],'running')  # AirPlay keeps running
            self.assertFalse(listening())
        finally:
            on=post('/dlna/1')
        self.assertEqual(on['protocols']['dlna'],{'enabled':True,'running':True})
        self.assertTrue(listening())

    def test_dlna_renderer_descriptions_are_xml(self):
        """The DLNA renderer runs beside AirPlay; its descriptions parse as XML."""
        import xml.etree.ElementTree as ET
        ns={'d':'urn:schemas-upnp-org:device-1-0','s':'urn:schemas-upnp-org:service-1-0'}
        port=None
        for candidate in range(49152,49168):
            try:
                with urllib.request.urlopen(f'http://127.0.0.1:{candidate}/dlna/device.xml',timeout=2) as response:
                    device=ET.fromstring(response.read()); port=candidate; break
            except OSError:
                continue
        self.assertIsNotNone(port,'DLNA renderer not listening')
        self.assertEqual(device.find('d:device/d:friendlyName',ns).text,NAME)
        self.assertEqual(device.find('d:device/d:deviceType',ns).text,'urn:schemas-upnp-org:device:MediaRenderer:1')
        for service in device.findall('d:device/d:serviceList/d:service',ns):
            with urllib.request.urlopen(f'http://127.0.0.1:{port}'+service.find('d:SCPDURL',ns).text,timeout=2) as response:
                scpd=ET.fromstring(response.read())
            variables={v.find('s:name',ns).text for v in scpd.findall('s:serviceStateTable/s:stateVariable',ns)}
            for argument in scpd.findall('s:actionList/s:action/s:argumentList/s:argument',ns):
                self.assertIn(argument.find('s:relatedStateVariable',ns).text,variables)

    def test_status_and_escaped_name(self):
        code, data = http()
        self.assertEqual(code, 200)
        self.assertEqual(data['receiverName'], NAME)
        self.assertEqual(data['service'], 'running')
        self.assertTrue(data['capabilities']['mirroring'])
        self.assertFalse(data['capabilities']['productionReady'])
        self.assertEqual(data['capabilities']['audioOutput'], 'host_stub')
        self.assertIsInstance(data['logs'], list)
        self.assertGreater(len(data['logs']), 0)
        self.assertEqual(data['status']['raop'], 'listening')

    def test_exact_path(self):
        for path in ('/status-not-a-route', '/start/extra', '/stop?x=1'):
            self.assertEqual(http(path)[0], 404)

    def test_graphic_eq_control(self):
        flat = '/eq/1,0' + ',0' * 32
        boosted = '/eq/1,-60' + ',30' * 16 + ',-20' * 16
        self.assertEqual(http(boosted, 'POST')[0], 403)
        code, body = http(boosted, 'POST', {'X-AirTizen-Control': '1'})
        self.assertEqual((code, body['eq']), (200, 'active'))
        for invalid in ('/eq/1,0', '/eq/3' + ',0' * 33, '/eq/1,0' + ',0' * 31 + ',x', flat + ','):
            self.assertEqual(http(invalid, 'POST', {'X-AirTizen-Control': '1'})[0], 400)
        code, body = http(flat, 'POST', {'X-AirTizen-Control': '1'})
        self.assertEqual((code, body['eq']), (200, 'bypass'))

    def test_audio_output_format(self):
        control = {'X-AirTizen-Control': '1'}
        self.assertEqual(http('/status')[1]['audio']['output'], 'pcm')
        self.assertEqual(http('/audio/state')[1], {'available': False, 'generation': 0, 'start': 1, 'latest': 0, 'codec': ''})
        self.assertEqual(http('/audio/state?generation=0&position=1500')[1]['available'], False)
        for missing in ('/audio/init/0', '/audio/init/x', '/audio/segment/0/1', '/audio/segment/1', '/audio/segment/0/x', '/audio/state?position=1'):
            self.assertEqual(http(missing)[0], 404)
        self.assertEqual(http('/output/ac3-4.1', 'POST')[0], 403)
        for invalid in ('/output/ac3', '/output/dts-7.1', '/output/'):
            self.assertEqual(http(invalid, 'POST', control)[0], 400)
        self.assertEqual(http('/output/dts-2.1', 'POST', control)[0], 200)
        audio = http('/status')[1]['audio']
        self.assertEqual((audio['output'], audio['bitstream']), ('dts-2.1', False))
        self.assertEqual(http('/output/ac3-4.1/20500/80', 'POST', control)[0], 200)
        audio = http('/status')[1]['audio']
        self.assertEqual((audio['output'], audio['rearDelayUs'], audio['crossoverHz']), ('ac3-4.1', 20500, 80))
        self.assertEqual(http('/output/ac3-4.1/4000/80/3000/1500/3', 'POST', control)[0], 200)
        audio = http('/status')[1]['audio']
        self.assertEqual((audio['rearDelayUs'], audio['frontDelayUs'], audio['subDelayUs'], audio['rearInverted'], audio['subInverted']), (4000, 3000, 1500, True, True))
        self.assertEqual(http('/output/ac3-4.1/4000/80/3000/1500/3/-120/60/-5/48', 'POST', control)[0], 200)
        audio = http('/status')[1]['audio']
        self.assertEqual((audio['levels'], audio['crossoverSlope']), ([-120, 60, -5], 48))
        for invalid in ('/61/0/0/24', '/0/-121/0/24', '/0/0', '/0/0/0', '/0/0/0/36', '/0/0/0/24/0'):
            self.assertEqual(http('/output/ac3-4.1/4000/80/3000/1500/3' + invalid, 'POST', control)[0], 400, invalid)
        self.assertEqual(http('/output/ac3-4.1/20500/80/0/0/0/0/0/0/24', 'POST', control)[0], 200)
        self.assertEqual(http('/test/pink/100/3', 'POST')[0], 403)
        for invalid in ('/test/white/100/3', '/test/sine/19/3', '/test/sine/20001/3', '/test/sine/100/0', '/test/sine/100/32', '/test/sine/100', '/test/sine/100/3/1'):
            self.assertEqual(http(invalid, 'POST', control)[0], 400, invalid)
        self.assertEqual(http('/test/sine/1000/5', 'POST', control), (200, {'signal': 'sine', 'hz': 1000, 'channels': 5}))
        self.assertEqual(http('/status')[1]['audio']['test'], {'signal': 'sine', 'hz': 1000, 'channels': 5})
        self.assertEqual(http('/test/off/1000/5', 'POST', control)[1]['signal'], 'off')
        self.assertEqual(http('/transition/fade', 'POST')[0], 403)
        self.assertEqual(http('/transition/crossfade', 'POST', control)[0], 404)
        for mode in ('fade', 'gapless', 'off'):
            self.assertEqual(http('/transition/' + mode, 'POST', control)[1]['audio']['transition'], mode)
        for invalid in ('/output/ac3-4.1/40001/80', '/output/ac3-4.1/0/50', '/output/ac3-4.1/0/130', '/output/ac3-4.1/0', '/output/ac3-4.1/0/80/1',
                        '/output/ac3-4.1/0/80/20001/0/0', '/output/ac3-4.1/0/80/0/20001/0', '/output/ac3-4.1/0/80/0/0/4', '/output/ac3-4.1/0/80/0/0', '/output/ac3-4.1/0/80/0/0/0/0'):
            self.assertEqual(http(invalid, 'POST', control)[0], 400)
        self.assertEqual(http('/output/pcm/12000/120', 'POST', control)[0], 200)
        self.assertEqual(http('/output/pcm', 'POST', control)[0], 200)
        self.assertEqual(http('/status')[1]['audio']['output'], 'pcm')

    def test_remote_volume_and_rename(self):
        import urllib.parse
        control={'X-AirTizen-Control':'1'}
        # No sender session yet: the TV remote cannot drive playback.
        self.assertEqual(http('/remote/playpause','POST')[0],403)
        self.assertEqual(http('/remote/playpause','POST',control)[0],409)
        self.assertEqual(http('/remote/reboot','POST',control)[0],409)
        state=http()[1]
        self.assertFalse(state['remote']['available'])
        self.assertIn('volumeDb',state['audio']);self.assertIn('volumeVersion',state['audio'])
        lite=http('/status?lite=1')[1]
        self.assertEqual(lite['logs'],[])
        # Rename: percent-encoded, printable ASCII, no dots, restarts discovery.
        for bad in ('/name/','/name/a.b','/name/%zz','/name/'+'x'*49,'/name/%20lead','/name/caf%C3%A9'):
            self.assertEqual(http(bad,'POST',control)[0],400,bad)
        self.assertEqual(http('/name/Living%20Room','POST')[0],403)
        code,body=http('/name/Living%20Room','POST',control)
        self.assertEqual((code,body['receiverName']),(200,'Living Room'))
        self.assertEqual(http()[1]['service'],'running')
        # Stop/start keeps the new name.
        http('/stop','POST',control);http('/start','POST',control)
        self.assertEqual(http()[1]['receiverName'],'Living Room')
        code,body=http('/name/'+urllib.parse.quote(NAME,safe=''),'POST',control)
        self.assertEqual((code,body['receiverName']),(200,NAME))

    def test_control_requires_header(self):
        self.assertEqual(http('/stop', 'POST')[0], 403)
        self.assertEqual(http()[1]['service'], 'running')

    def test_foreign_origin_rejected(self):
        self.assertEqual(http('/stop', 'POST', {'Origin': 'https://untrusted.example', 'X-AirTizen-Control': '1'})[0], 403)
        self.assertEqual(http('/stop', 'POST', {'Origin': 'file://', 'X-AirTizen-Control': '1'})[0], 403)

    def test_host_rebinding_rejected(self):
        response = wire(b'GET /status HTTP/1.1\r\nHost: untrusted.example:45110\r\n\r\n')
        self.assertIn(b'403 Forbidden', response)

    def test_fragmented_request_and_content_length(self):
        response = wire(b'GET /status HTTP/1.1\r\nHost: 127.0.0.1:45110\r\n\r\n', True)
        header, body = response.split(b'\r\n\r\n', 1)
        fields = dict(line.split(b': ', 1) for line in header.split(b'\r\n')[1:])
        self.assertEqual(int(fields[b'Content-Length']), len(body))
        self.assertTrue(json.loads(body)['ok'])

    def test_preflight(self):
        response = wire(b'OPTIONS /start HTTP/1.1\r\nHost: 127.0.0.1:45110\r\nOrigin: null\r\nAccess-Control-Request-Headers: x-airtizen-control\r\n\r\n')
        self.assertIn(b'204 No Content', response)
        self.assertTrue(response.endswith(b'\r\n\r\n'))

    def test_oversized_headers_and_body(self):
        response = wire(b'GET /status HTTP/1.1\r\nHost: 127.0.0.1:45110\r\nX-Test: '+b'x'*4050)
        self.assertIn(b'431 ', response)
        response = wire(b'POST /start HTTP/1.1\r\nHost: 127.0.0.1:45110\r\nContent-Length: 5\r\n\r\n12345')
        self.assertIn(b'413 ', response)

    def test_concurrent_status(self):
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            for code, data in pool.map(lambda _: http(), range(16)):
                self.assertEqual(code, 200)
                self.assertTrue(data['ok'])

    def test_pair_verify_real_crypto(self):
        self.verify_pairing('RTSP/1.0', True)

    def test_http_pair_verify_real_crypto(self):
        self.verify_pairing('HTTP/1.1', False)

    def verify_pairing(self, protocol, cseq):
        challenge = bytes(range(16))
        signing = ed25519.Ed25519PrivateKey.generate()
        ephemeral = x25519.X25519PrivateKey.generate()
        signing_pub = signing.public_key().public_bytes_raw()
        ephemeral_pub = ephemeral.public_key().public_bytes_raw()
        with socket.create_connection(('127.0.0.1',5000),timeout=4) as sock:
            def exchange(path, body, sequence, method="POST", apple_challenge=False):
                request=(f'{method} {path} {protocol}\r\n'+(f'CSeq: {sequence}\r\n' if cseq else '')+
                    (f'Apple-Challenge: {base64.b64encode(challenge).decode().rstrip("=")}\r\n' if apple_challenge else '')+
                    f'Content-Length: {len(body)}\r\n\r\n').encode()+body
                sock.sendall(request)
                response=b''
                while b'\r\n\r\n' not in response:
                    response+=sock.recv(8192)
                header,payload=response.split(b'\r\n\r\n',1)
                self.assertTrue(header.startswith((protocol+' 200 OK').encode()))
                if apple_challenge:self.assert_apple_response(header,challenge,'127.0.0.1')
                fields=dict(line.split(b': ',1) for line in header.split(b'\r\n')[1:])
                length=int(fields.get(b'Content-Length',b'0'))
                while len(payload)<length:
                    block=sock.recv(length-len(payload))
                    if not block: self.fail('Receiver closed handshake early')
                    payload+=block
                return payload
            exchange('*',b'',0,'OPTIONS',True)
            info=plistlib.loads(exchange('/info',b'',1,'GET'))
            server_signing=exchange('/pair-setup',signing_pub,2)
            self.assertEqual(info['pk'],server_signing)
            self.assertEqual(len(server_signing),32)
            handshake=exchange('/pair-verify',b'\x01\x00\x00\x00'+ephemeral_pub+signing_pub,3)
            self.assertEqual(len(handshake),96)
            server_ephemeral=handshake[:32]
            shared=ephemeral.exchange(x25519.X25519PublicKey.from_public_bytes(server_ephemeral))
            key=hashlib.sha512(b'Pair-Verify-AES-Key'+shared).digest()[:16]
            iv=hashlib.sha512(b'Pair-Verify-AES-IV'+shared).digest()[:16]
            cipher=Cipher(algorithms.AES(key),modes.CTR(iv))
            server_signature=cipher.decryptor().update(handshake[32:])
            ed25519.Ed25519PublicKey.from_public_bytes(server_signing).verify(server_signature,server_ephemeral+ephemeral_pub)
            client_signature=signing.sign(ephemeral_pub+server_ephemeral)
            encryptor=cipher.encryptor()
            encryptor.update(bytes(64))
            exchange('/pair-verify',b'\x00\x00\x00\x00'+encryptor.update(client_signature),4)
            state=http()[1]
            self.assertEqual(state['status']['pair'],'verified')
            self.assertTrue(any('signature verified' in line for line in state['logs']))

    def test_raop_info_identity(self):
        response=rtsp('GET','/info')
        self.assertIn(b'200 OK',response)
        info=plistlib.loads(response.split(b'\r\n\r\n',1)[1])
        self.assertEqual(info['name'],NAME)
        self.assertEqual(info['model'],'AirTizen1,1')
        self.assertEqual(len(info['pk']),32)
        self.assertNotEqual(info['deviceID'],'A1:B2:C3:D4:E5:F6')
        self.assertEqual(info['features'],0x4803a393)
        self.assertEqual({entry['type'] for entry in info['audioFormats']},{100,101})
        self.assertTrue(all(entry['audioOutputFormats']==0x1d40000 for entry in info['audioFormats']))
        display=info['displays'][0]
        self.assertEqual((display['width'],display['height'],display['maxFPS']),(1920,1080,30))
        self.assertAlmostEqual(display['refreshRate'],1/60)
        self.assertEqual(display['uuid'],info['pi'])
        self.assertEqual({item['type'] for item in info['audioLatencies']},{100,101})
        self.assertFalse(info['keepAliveLowPower'])
        self.assertFalse(info['keepAliveSendStatsAsBody'])

    def assert_apple_response(self, header, challenge, local_ip):
        fields=dict(line.split(b': ',1) for line in header.split(b'\r\n')[1:])
        self.assertIn(b'Apple-Response',fields)
        encoded=fields[b'Apple-Response']
        self.assertNotIn(b'=',encoded)
        signature=base64.b64decode(encoded+b'==',validate=True)
        self.assertEqual(len(signature),256)
        public=serialization.load_pem_public_key((ROOT/'tests/fixtures/airport-public.pem').read_bytes()).public_numbers()
        block=pow(int.from_bytes(signature,'big'),public.e,public.n).to_bytes(256,'big')
        with urllib.request.urlopen('http://127.0.0.1:5000/info',timeout=2) as response:
            device_id=plistlib.loads(response.read())['deviceID']
        address=socket.inet_pton(socket.AF_INET6 if ':' in local_ip else socket.AF_INET,local_ip)
        payload=challenge+address+bytes.fromhex(device_id.replace(':',''))
        payload=payload.ljust(32,b'\0')
        self.assertEqual(block,b'\0\1'+b'\xff'*(256-len(payload)-3)+b'\0'+payload)

    def test_apple_challenge_encodings_and_rejections(self):
        for size in (1,2,3,15,16):
            challenge=bytes(range(size))
            for padded in (True,False):
                text=base64.b64encode(challenge).decode()
                if not padded:text=text.rstrip('=')
                reply=rtsp('OPTIONS',headers={'Apple-Challenge':text})
                header=reply.split(b'\r\n\r\n',1)[0]
                self.assertTrue(header.startswith(b'RTSP/1.0 200 OK'))
                self.assert_apple_response(header,challenge,'127.0.0.1')
        for text in ('','!','A','AB','AQ===','AQ==trailing','====',base64.b64encode(bytes(17)).decode()):
            reply=rtsp('OPTIONS',headers={'Apple-Challenge':text})
            self.assertTrue(reply.startswith(b'RTSP/1.0 400 Bad Request'),reply)
            self.assertNotIn(b'Apple-Response:',reply)
            self.assertIn(b'Content-Length: 0\r\n',reply)
        self.assertEqual(http()[0],200)

    def test_apple_challenge_diagnostics_exclude_challenge_and_signature(self):
        challenge=secrets.token_bytes(16);text=base64.b64encode(challenge).decode().rstrip('=')
        reply=rtsp('OPTIONS',headers={'Apple-Challenge':text})
        fields=dict(line.split(b': ',1) for line in reply.split(b'\r\n\r\n',1)[0].split(b'\r\n')[1:])
        logs='\n'.join(http()[1]['logs'])
        self.assertIn('Apple-Challenge answered: RSA-2048 response signed',logs)
        self.assertNotIn(text,logs)
        self.assertNotIn(fields[b'Apple-Response'].decode(),logs)
        reply=rtsp('OPTIONS')
        self.assertNotIn(b'Apple-Response:',reply)
        self.assertIn('OPTIONS probe: Apple-Challenge absent','\n'.join(http()[1]['logs']))

    @staticmethod
    def txt_fields(data):
        fields={};position=0
        while position<len(data):
            length=data[position];position+=1
            item=data[position:position+length].decode();position+=length
            key,_,value=item.partition('=');fields[key]=value
        return fields

    def test_http_info_qualifiers_and_persistent_empty_responses(self):
        client=HTTPConnection('127.0.0.1',5000,timeout=2)
        try:
            client.request('GET','/info',headers={'CSeq':'7'})
            response=client.getresponse()
            self.assertEqual((response.version,response.status),(11,200))
            self.assertEqual(response.getheader('CSeq'),'7')
            info=plistlib.loads(response.read())
            body=plistlib.dumps({'qualifier':['txtAirPlay','txtRAOP']},fmt=plistlib.FMT_BINARY)
            client.request('GET','/info',body,{'Content-Type':'application/x-apple-binary-plist'})
            response=client.getresponse();self.assertEqual(response.status,200)
            qualified=plistlib.loads(response.read())
            self.assertEqual(set(qualified),{'txtAirPlay','txtRAOP'})
            for key in ('txtAirPlay','txtRAOP'):
                self.assertEqual(bytes.fromhex(self.txt_fields(qualified[key])['pk']),info['pk'])
            self.assertEqual(self.txt_fields(qualified['txtAirPlay'])['pi'],info['pi'])
            # An empty HTTP reply must have a length, otherwise the client
            # waits for EOF while the receiver keeps this socket open.
            client.request('POST','/feedback',b'')
            response=client.getresponse()
            self.assertEqual(response.status,200)
            self.assertEqual(response.getheader('Content-Length'),'0')
            self.assertEqual(response.read(),b'')
            client.request('GET','/info?txtAirPlay')
            response=client.getresponse();self.assertEqual(response.status,200)
            self.assertEqual(plistlib.loads(response.read())['txtAirPlay'],qualified['txtAirPlay'])
        finally:client.close()

    def test_pipelined_mixed_protocol_requests_and_fragmented_body(self):
        messages=[
            b'GET /info?txtAirPlay HTTP/1.1\r\nHost: receiver\r\n\r\n',
            b'GET /info RTSP/1.0\r\nCSeq: 1\r\n\r\n',
            b'POST /feedback HTTP/1.1\r\nContent-Length: 0\r\n\r\n',
            b'POST /pair-setup RTSP/1.0\r\nCSeq: 2\r\nContent-Length: 32\r\n\r\n'+bytes(32)]
        pending=b'';bodies=[]
        with socket.create_connection(('127.0.0.1',5000),timeout=2) as sender:
            # Coalesce complete requests, but split the final body across reads.
            packed=b''.join(messages)
            sender.sendall(packed[:-17]);time.sleep(.02);sender.sendall(packed[-17:])
            for protocol in (b'HTTP/1.1',b'RTSP/1.0',b'HTTP/1.1',b'RTSP/1.0'):
                while b'\r\n\r\n' not in pending:
                    part=sender.recv(8192);self.assertTrue(part);pending+=part
                header,pending=pending.split(b'\r\n\r\n',1)
                self.assertTrue(header.startswith(protocol+b' 200 '),header)
                fields=dict(line.split(b': ',1) for line in header.split(b'\r\n')[1:])
                length=int(fields[b'Content-Length'])
                while len(pending)<length:
                    part=sender.recv(8192);self.assertTrue(part);pending+=part
                bodies.append(pending[:length]);pending=pending[length:]
        self.assertEqual(bodies[2],b'')
        self.assertEqual(bodies[3],plistlib.loads(bodies[1])['pk'])
        self.assertEqual(bytes.fromhex(self.txt_fields(plistlib.loads(bodies[0])['txtAirPlay'])['pk']),bodies[3])

    def test_info_rejects_malformed_qualifiers(self):
        for value in ([],{'qualifier':'txtAirPlay'},{'qualifier':[123]}):
            body=plistlib.dumps(value,fmt=plistlib.FMT_BINARY)
            self.assertIn(b'400 Bad Request',rtsp('GET','/info',body))

    def test_handshake_logs_status_without_credentials(self):
        secret='never-log-iphone-secret'
        request=urllib.request.Request('http://127.0.0.1:5000/info?txtAirPlay&token='+secret,
            headers={'Authorization':secret})
        with urllib.request.urlopen(request,timeout=2) as response:self.assertEqual(response.status,200)
        logs='\n'.join(http()[1]['logs'])
        self.assertIn('GET /info status=200',logs)
        self.assertNotIn(secret,logs)

    def test_url_video_reverse_events(self):
        def command(path,body=b''):
            req=urllib.request.Request('http://127.0.0.1:5000'+path,data=body,method='POST')
            with urllib.request.urlopen(req,timeout=3) as response:
                self.assertEqual(response.status,200);return response.read()
        with socket.create_connection(('127.0.0.1',5000),timeout=3) as reverse:
            pending=b''
            def message():
                nonlocal pending
                while b'\r\n\r\n' not in pending:
                    block=reverse.recv(4096)
                    if not block:self.fail('Reverse channel closed')
                    pending+=block
                header,pending=pending.split(b'\r\n\r\n',1)
                fields=dict(line.split(b': ',1) for line in header.split(b'\r\n')[1:])
                length=int(fields.get(b'Content-Length',b'0'))
                while len(pending)<length:pending+=reverse.recv(4096)
                body,pending=pending[:length],pending[length:]
                return header,body
            reverse.sendall(b'POST /reverse HTTP/1.1\r\nHost: 127.0.0.1:5000\r\nX-Apple-Session-ID: 12345678-1234-1234-1234-123456789ABC\r\nUpgrade: PTTH/1.0\r\nConnection: Upgrade\r\nContent-Length: 0\r\n\r\n')
            self.assertIn(b'101 Switching Protocols',message()[0])
            command('/play',plistlib.dumps({'Content-Location':'http://192.0.2.1/example.mp4'},fmt=plistlib.FMT_BINARY))
            def event(expected):
                header,body=message();self.assertTrue(header.startswith(b'POST /event HTTP/1.1'))
                self.assertEqual(plistlib.loads(body)['state'],expected)
                reverse.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n')
            event('loading')
            generation=http()[1]['playback']['generation']
            path='/playback/report?generation='+str(generation)+'&position=1&duration=30&ready=1&failed=0'
            self.assertEqual(http(path,'POST',{'X-AirTizen-Control':'1'})[0],200)
            event('playing');command('/rate?value=0');event('paused')
            self.assertEqual(http(path+'&ended=2','POST',{'X-AirTizen-Control':'1'})[0],404)
            self.assertEqual(http(path+'&ended=1','POST',{'X-AirTizen-Control':'1'})[0],200)
            event('stopped')
            self.assertFalse(http()[1]['playback']['active'])
            command('/stop')
            self.assertEqual(http()[1]['service'],'running')
        with urllib.request.urlopen('http://127.0.0.1:5000/server-info',timeout=3) as response:
            self.assertEqual(plistlib.loads(response.read())['model'],'AirTizen1,1')

    def test_youtube_hls_over_fcup(self):
        """iOS YouTube app: playlists arrive over the reverse channel, the TV player gets local URLs."""
        session='87654321-4321-4321-4321-CBA987654321'
        master=(b'#EXTM3U\n'
            b'#EXT-X-MEDIA:URI="mlhls://localhost/itag/233/audio.m3u8",TYPE=AUDIO,GROUP-ID="a",NAME="en",DEFAULT=YES\n'
            b'#EXT-X-STREAM-INF:BANDWIDTH=4000000,CODECS="avc1.640028,mp4a.40.2",RESOLUTION=1920x1080,AUDIO="a"\n'
            b'mlhls://localhost/itag/137/video.m3u8\n'
            b'#EXT-X-STREAM-INF:BANDWIDTH=9000000,CODECS="vp09.00.51.08,mp4a.40.2",RESOLUTION=1920x1080,AUDIO="a"\n'
            b'mlhls://localhost/itag/248/video.m3u8\n')
        media=(b'#EXTM3U\n#EXT-X-TARGETDURATION:5\n'
            b'#YT-EXT-CONDENSED-URL:BASE-URI="https://rr1.googlevideo.com/videoplayback/id/x",PARAMS="begin,len",PREFIX="s/"\n'
            b'#EXTINF:5.0,\ns/0/5000\n#EXT-X-ENDLIST\n')
        def command(method,path,body=b''):
            req=urllib.request.Request('http://127.0.0.1:5000'+path,data=body,method=method,headers={'X-Apple-Session-ID':session,'Content-Type':'application/x-apple-binary-plist'})
            with urllib.request.urlopen(req,timeout=3) as response:
                self.assertEqual(response.status,200);return response.read()
        with socket.create_connection(('127.0.0.1',5000),timeout=3) as reverse:
            pending=b''
            def message():
                nonlocal pending
                while b'\r\n\r\n' not in pending:
                    block=reverse.recv(4096)
                    if not block:self.fail('Reverse channel closed')
                    pending+=block
                header,pending=pending.split(b'\r\n\r\n',1)
                fields=dict(line.split(b': ',1) for line in header.split(b'\r\n')[1:])
                length=int(fields.get(b'Content-Length',b'0'))
                while len(pending)<length:pending+=reverse.recv(4096)
                body,pending=pending[:length],pending[length:]
                return header,body
            reverse.sendall(('POST /reverse HTTP/1.1\r\nHost: 127.0.0.1:5000\r\nX-Apple-Session-ID: '+session+'\r\nUpgrade: PTTH/1.0\r\nConnection: Upgrade\r\nContent-Length: 0\r\n\r\n').encode())
            self.assertIn(b'101 Switching Protocols',message()[0])
            command('POST','/play',plistlib.dumps({'Content-Location':'mlhls://localhost/master.m3u8','Start-Position-Seconds':12.0,'uuid':'u1','clientProcName':'YouTube;'},fmt=plistlib.FMT_BINARY))
            served=[]
            for _ in range(3):
                while True:
                    header,body=message()
                    self.assertTrue(header.startswith(b'POST /event HTTP/1.1'))
                    request=plistlib.loads(body)
                    if 'category' not in request: break
                    reverse.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n')  # playback state event
                self.assertIn(('X-Apple-Session-ID: '+session).encode(),header)
                self.assertEqual(request.get('type'),'unhandledURLRequest',request)
                url=request['request']['FCUP_Response_URL'];served.append(url)
                self.assertEqual(request['request']['FCUP_Response_Headers']['X-Playback-Session-Id'],session)
                reverse.sendall(b'HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n')
                data=master if url.endswith('/master.m3u8') else media
                command('POST','/action',plistlib.dumps({'type':'unhandledURLResponse','params':{'FCUP_Response_URL':url,'FCUP_Response_Data':data,'FCUP_Response_StatusCode':200,'FCUP_Response_RequestID':request['request']['FCUP_Response_RequestID']}},fmt=plistlib.FMT_BINARY))
            # The VP9 variant is filtered out, so it is never requested.
            self.assertEqual(served,['mlhls://localhost/master.m3u8','mlhls://localhost/itag/233/audio.m3u8','mlhls://localhost/itag/137/video.m3u8'])
            playback=http()[1]['playback']
            self.assertTrue(playback['active']);self.assertEqual(playback['start'],12)
            self.assertRegex(playback['url'],r'^http://127\.0\.0\.1:45110/hls/\d+/master\.m3u8$')
            local=playback['url'][len('http://127.0.0.1:45110'):]
            req=urllib.request.Request('http://127.0.0.1:45110'+local,headers={'X-AirTizen-Control':'1'})
            with urllib.request.urlopen(req,timeout=3) as response:
                self.assertEqual(response.headers['Content-Type'],'application/vnd.apple.mpegurl')
                text=response.read().decode()
            self.assertNotIn('mlhls://',text);self.assertNotIn('vp09',text)
            self.assertIn(local.replace('master.m3u8','1.m3u8'),text)
            req=urllib.request.Request('http://127.0.0.1:45110'+local.replace('master','1'),headers={'X-AirTizen-Control':'1'})
            with urllib.request.urlopen(req,timeout=3) as response:
                self.assertIn('https://rr1.googlevideo.com/videoplayback/id/x/begin/0/len/5000',response.read().decode())
            self.assertEqual(http(local.replace('master','9'),'GET',{'X-AirTizen-Control':'1'})[0],404)
            self.assertEqual(plistlib.loads(command('PUT','/setProperty?selectedMediaArray',plistlib.dumps({'value':[]},fmt=plistlib.FMT_BINARY)))['errorCode'],0)
            command('POST','/getProperty?playbackAccessLog')
            info=plistlib.loads(urllib.request.urlopen('http://127.0.0.1:5000/playback-info',timeout=3).read())
            self.assertIn('playbackLikelyToKeepUp',info)
            command('POST','/stop')
            self.assertFalse(http()[1]['playback']['active'])
            self.assertEqual(http(local,'GET',{'X-AirTizen-Control':'1'})[0],404)

    def test_video_connection_pairs_without_cseq(self):
        """YouTube's AirPlay video connection: RTSP pair-verify, no CSeq, with X-Apple-Session-ID."""
        signing=ed25519.Ed25519PrivateKey.generate();ecdh=x25519.X25519PrivateKey.generate()
        body=b'\x01\x00\x00\x00'+ecdh.public_key().public_bytes(serialization.Encoding.Raw,serialization.PublicFormat.Raw)+signing.public_key().public_bytes(serialization.Encoding.Raw,serialization.PublicFormat.Raw)
        def raw(headers):
            with socket.create_connection(('127.0.0.1',5000),timeout=4) as sock:
                sock.sendall(('POST /pair-verify RTSP/1.0\r\n'+headers+'Content-Type: application/octet-stream\r\nContent-Length: %d\r\n\r\n'%len(body)).encode()+body)
                data=b''
                while b'\r\n\r\n' not in data:
                    block=sock.recv(4096)
                    if not block:break
                    data+=block
                head,_,rest=data.partition(b'\r\n\r\n')
                length=int(dict(l.split(b': ',1) for l in head.split(b'\r\n')[1:]).get(b'Content-Length',b'0'))
                while len(rest)<length:rest+=sock.recv(4096)
                return head,rest
        head,rest=raw('X-Apple-Session-ID: 87654321-4321-4321-4321-CBA987654321\r\n')
        # Like UxPlay: 200 (no key material without a pair-setup on this connection); the connection stays open.
        self.assertTrue(head.startswith(b'RTSP/1.0 200 OK'),head);self.assertNotIn(b'Connection: close',head)
        head,_=raw('')
        self.assertTrue(head.startswith(b'RTSP/1.0 400'),head)

    def test_raop_options(self):
        response = rtsp('OPTIONS')
        self.assertIn(b'RTSP/1.0 200 OK', response)
        self.assertIn(b'Public:', response)
        self.assertIn(b'RECORD', response)
        self.assertIn(b'Server: AirTunes/220.68\r\n',response)
        self.assertNotIn(b'PAUSE',response)
        self.assertIn(b'501 Not Implemented',rtsp('PAUSE'))

    def test_unknown_session_requests_keep_sender_connected(self):
        """A track change must never be turned into a dropped sender."""
        def exchange(sock, method, path='*', cseq=1):
            sock.sendall(f'{method} {path} RTSP/1.0\r\nCSeq: {cseq}\r\nContent-Length: 0\r\n\r\n'.encode())
            data=b''
            while b'\r\n\r\n' not in data:
                block=sock.recv(8192)
                if not block: return data
                data+=block
            return data
        with socket.create_connection(('127.0.0.1', 5000), timeout=4) as sock:
            for cseq, method in enumerate(('SETRATEANCHORTIME','FLUSHBUFFERED','SETPEERS','SETPEERSX','SETMAGICCOOKIE'), 10):
                self.assertIn(b'200 OK', exchange(sock,method,cseq=cseq), method)
            self.assertIn(b'501 Not Implemented', exchange(sock,'PAUSE',cseq=1))
            self.assertIn(b'200 OK', exchange(sock,'POST','/audioMode',cseq=2))
            self.assertIn(b'404 Not Found', exchange(sock,'POST','/unknown',cseq=3))
            self.assertIn(b'200 OK', exchange(sock,'OPTIONS',cseq=4))

    def test_options_header_diagnostics_redact_identifiers(self):
        secret='never-print-device-identity-0123456789'
        headers={'User-Agent':'AirPlay/901.33.7 ('+secret+')','DACP-ID':secret,
            'X-Apple-Session-ID':secret,'Authorization':secret,'X-Private-'+secret:secret}
        reply=rtsp('OPTIONS','rtsp://192.0.2.44/'+secret,headers=headers)
        self.assertTrue(reply.startswith(b'RTSP/1.0 200 OK'))
        logs='\n'.join(http()[1]['logs'])
        self.assertIn('protocol=RTSP/1.0 target=rtsp-uri',logs)
        self.assertIn('OPTIONS header User-Agent: AirPlay/901.33.7 bytes=',logs)
        self.assertIn('OPTIONS header DACP-ID: redacted bytes=',logs)
        self.assertIn('OPTIONS header <other>: redacted bytes=',logs)
        self.assertNotIn(secret,logs)
        rtsp('OPTIONS',headers={'User-Agent':'AirPlay/12345678901234567890'+secret})
        logs='\n'.join(http()[1]['logs'])
        self.assertIn('target=asterisk',logs)
        self.assertIn('OPTIONS header User-Agent: redacted bytes=',logs)
        self.assertNotIn(secret,logs)

    def test_discovery_profile_switch_preserves_identity_and_metadata(self):
        def info(path='/info'):
            with urllib.request.urlopen('http://127.0.0.1:5000'+path,timeout=2) as response:
                return plistlib.loads(response.read())
        original=info()
        self.assertEqual(http('/discovery/uxplay-test','POST')[0],403)
        self.assertEqual(http('/discovery/invalid','POST',{'X-AirTizen-Control':'1'})[0],404)
        self.assertEqual(http('/discovery/native')[0],405)
        try:
            for profile,features,model in (('uxplay-test',0x5a7ffef7,'AppleTV3,2'),('native',0x4803a393,'AirTizen1,1')):
                with socket.create_connection(('127.0.0.1',5000),timeout=2) as previous:
                    previous.sendall(b'OPTIONS * RTSP/1.0\r\nCSeq: 1\r\n\r\n')
                    old=b''
                    while b'\r\n\r\n' not in old:old+=previous.recv(4096)
                    code,state=http('/discovery/'+profile,'POST',{'X-AirTizen-Control':'1'})
                    self.assertEqual(code,200)
                    self.assertEqual(previous.recv(4096),b'')
                self.assertEqual(state['receiverName'],NAME)
                self.assertEqual(state['service'],'running')
                self.assertEqual(state['discovery']['profile'],profile)
                self.assertIn('Discovery profile='+profile,'\n'.join(state['logs']))
                self.assertEqual(state['discovery']['implementedFeatures'],'0x4803a393,0x0')
                self.assertEqual(state['discovery']['experimental'],profile=='uxplay-test')
                self.assertFalse(state['capabilities']['productionReady'])
                current=info();server=info('/server-info')
                self.assertEqual((current['features'],server['features']),(features,0x27F))  # YouTube: legacy video set
                self.assertEqual((current['model'],server['model']),(model,model))
                self.assertEqual(current['displays'][0]['rotation'],bool(features & (1<<8)))
                self.assertEqual((current['deviceID'],current['pi']),(original['deviceID'],original['pi']))
                qualified=info('/info?txtAirPlay&txtRAOP')
                air=self.txt_fields(qualified['txtAirPlay']);raop=self.txt_fields(qualified['txtRAOP'])
                self.assertEqual(raop['ft'],air['features'])
                self.assertEqual(int(raop['ft'].split(',')[0],16),features)
                self.assertEqual((raop['am'],air['model']),(model,model))
                self.assertEqual((raop['vs'],air['srcvers'],current['sourceVersion']),('220.68',)*3)
                self.assertEqual(bytes.fromhex(raop['pk']),current['pk'])
                self.assertEqual(raop['pk'],air['pk'])
                if profile=='uxplay-test':
                    self.assertEqual((raop['rhd'],raop['sv'],raop['cn']),('5.6.0.0','false','0,1,2,3'))
                else:self.assertEqual(raop['cn'],'1,2,3')
        finally:http('/discovery/native','POST',{'X-AirTizen-Control':'1'})

    def test_raop_malformed_inputs(self):
        for method, path, body in [('SET_PARAMETER','*',b'volume: 0'), ('SETUP','*',b'bad'),
                                    ('POST','/pair-setup',b'bad'),
                                    ('POST','/fp-setup',b'bad')]:
            with self.subTest(method=method,path=path):
                self.assertIn(b'400 Bad Request', rtsp(method,path,body))
        for obj in ({'eiv':b''}, {'eiv':b'a'*16,'ekey':b'b'}, {'streams':[{'type':96}]}, {}):
            response = rtsp('SETUP', body=plistlib.dumps(obj,fmt=plistlib.FMT_BINARY))
            # Audio stream setup without preceding cryptographic setup must not crash.
            self.assertTrue(response.startswith(b'RTSP/1.0 '), response)
        # Unknown pair-verify formats (video connections) get an empty 200 and stay open.
        response=rtsp('POST','/pair-verify',b'\x06\x01\x01'+b'x'*34)
        self.assertTrue(response.startswith(b'RTSP/1.0 200 OK'),response)
        bad_mode=bytearray(16);bad_mode[4]=3;bad_mode[14]=255
        self.assertTrue(rtsp('POST','/fp-setup',bad_mode).startswith(b'RTSP/1.0 '))
        self.assertEqual(http()[0], 200)

    def test_mdns_records_and_capabilities(self):
        def name(packet,offset):
            labels=[]
            while packet[offset]:
                length=packet[offset];offset+=1
                labels.append(packet[offset:offset+length].decode())
                offset+=length
            return '.'.join(labels),offset+1
        with socket.socket(socket.AF_INET,socket.SOCK_DGRAM,socket.IPPROTO_UDP) as sock:
            sock.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
            sock.bind(('',5353))
            sock.setsockopt(socket.IPPROTO_IP,socket.IP_ADD_MEMBERSHIP,socket.inet_aton('224.0.0.251')+socket.inet_aton('0.0.0.0'))
            sock.settimeout(7)
            question=b''.join(bytes([len(part)])+part for part in (b'_raop',b'_tcp',b'local'))+b'\0'
            sock.sendto(struct.pack('!6H',0,0,1,0,0,0)+question+struct.pack('!HH',12,1),('224.0.0.251',5353))
            for _ in range(30):
                packet,_=sock.recvfrom(4096)
                if len(packet)>=12 and packet[2]&128 and NAME.encode() in packet:break
            else:self.fail('Receiver did not advertise its identity')
        self.assertEqual(struct.unpack('!H',packet[6:8])[0],7)
        position=12;types=[];texts=[];txt_records={}
        for _ in range(7):
            owner,position=name(packet,position)
            kind,cls,ttl,size=struct.unpack('!HHIH',packet[position:position+10]);position+=10
            payload=packet[position:position+size];position+=size;types.append(kind)
            self.assertEqual(ttl,120)
            if kind!=12:self.assertTrue(cls&0x8000)
            if kind==33:self.assertEqual(struct.unpack('!H',payload[4:6])[0],5000)
            if kind==1:self.assertFalse(socket.inet_ntoa(payload).startswith('127.'))
            if kind==16:
                txt_records['txtAirPlay' if '._airplay.' in owner else 'txtRAOP']=payload
                pos=0
                while pos<len(payload):
                    length=payload[pos];texts.append(payload[pos+1:pos+1+length].decode());pos+=length+1
        self.assertEqual(sorted(types),[1,12,12,16,16,33,33])
        self.assertIn('cn=1,2,3',texts)
        self.assertIn('ft=0x4803a393,0x0',texts)
        self.assertIn('am=AirTizen1,1',texts)
        feature=[v for v in texts if v.startswith('features=')][0]
        bits=int(feature.split('=')[1].split(',')[0],16)
        self.assertFalse(bits & (1<<2))
        self.assertTrue(bits & (1<<0))
        self.assertTrue(bits & (1<<7))
        with urllib.request.urlopen('http://127.0.0.1:5000/info',timeout=2) as response:info=plistlib.loads(response.read())
        for text in txt_records.values():self.assertEqual(bytes.fromhex(self.txt_fields(text)['pk']),info['pk'])
        self.assertEqual(self.txt_fields(txt_records['txtAirPlay'])['pi'],info['pi'])

    def test_rejects_unsupported_audio_negotiation(self):
        for stream in ({'type':96,'ct':999}, {'type':96,'ct':2,'spf':65536},
                       {'type':96,'ct':2,'sr':192000}, {'type':96,'ct':2,'ch':8},
                       {'type':96,'ct':8,'spf':352}, {'type':96,'ct':'ALAC'}, {'type':96,'ct':2,'audioFormat':1<<19}, {'type':96,'ct':8,'audioFormat':1<<18}, {'type':96,'ct':2,'audioFormat':1<<20,'sr':44100}):
            with self.subTest(stream=stream):
                body=plistlib.dumps({'streams':[stream]},fmt=plistlib.FMT_BINARY)
                self.assertIn(b'400 Bad Request',rtsp('SETUP',body=body))

    def test_mirroring_requires_initial_session(self):
        body = plistlib.dumps({'streams':[{'type':110,'streamConnectionID':1}]},fmt=plistlib.FMT_BINARY)
        self.assertIn(b'400 Bad Request', rtsp('SETUP',body=body))

    def test_zy_discovery_profile_leaves_stopped_receiver_offline(self):
        try:
            self.assertEqual(http('/stop','POST',{'X-AirTizen-Control':'1'})[1]['service'],'offline')
            code,state=http('/discovery/uxplay-test','POST',{'X-AirTizen-Control':'1'})
            self.assertEqual(code,200)
            self.assertEqual(state['service'],'offline')
            self.assertEqual(state['discovery']['profile'],'uxplay-test')
            with socket.socket() as sock:
                sock.settimeout(.2)
                self.assertNotEqual(sock.connect_ex(('127.0.0.1',5000)),0)
        finally:
            http('/discovery/native','POST',{'X-AirTizen-Control':'1'})
            http('/start','POST',{'X-AirTizen-Control':'1'})

    def test_zz_lifecycle(self):
        for _ in range(3):
            self.assertEqual(http('/stop','POST',{'X-AirTizen-Control':'1'})[1]['service'], 'offline')
            self.assertEqual(http('/start','POST',{'X-AirTizen-Control':'1'})[1]['service'], 'running')
            self.assertIn(b'200 OK', rtsp('OPTIONS'))
        self.assertEqual(http('/start','POST',{'X-AirTizen-Control':'1'})[1]['service'], 'running')


class TokenControl(unittest.TestCase):
    def test_runtime_requires_configured_nonce(self):
        token=secrets.token_hex(32)
        with tempfile.TemporaryFile() as log:
            process=subprocess.Popen([str(BINARY)],stdout=log,stderr=log,env=dict(os.environ,AIRTIZEN_CONTROL_TOKEN=token))
            try:
                for _ in range(50):
                    self.assertIsNone(process.poll())
                    try:
                        if http()[0]==403: break
                    except OSError: time.sleep(.1)
                self.assertEqual(http()[0],403)
                self.assertEqual(http(headers={'Origin':'null','X-AirTizen-Control':'1'})[0],403)
                self.assertEqual(http(headers={'X-AirTizen-Control':'0'*64})[0],403)
                self.assertEqual(http(headers={'X-AirTizen-Control':token})[0],200)
                self.assertEqual(http('/status?token='+token)[0],200)
                self.assertEqual(http('/status?token='+'0'*64)[0],403)
                self.assertEqual(http('/stop?token='+token,'POST',{'X-AirTizen-Control':'1'})[0],403)
                self.assertEqual(http('/discovery/uxplay-test?token='+token,'POST',{'X-AirTizen-Control':'1'})[0],403)
                self.assertEqual(http('/discovery/uxplay-test','POST',{'X-AirTizen-Control':'0'*64})[0],403)
                self.assertEqual(http('/discovery/uxplay-test','POST',{'X-AirTizen-Control':token})[1]['discovery']['profile'],'uxplay-test')
                self.assertEqual(http('/discovery/native','POST',{'X-AirTizen-Control':token})[1]['discovery']['profile'],'native')
                self.assertEqual(http('/stop','POST',{'X-AirTizen-Control':token})[0],200)
                self.assertEqual(http('/start','POST',{'X-AirTizen-Control':token})[0],200)
                # Tizen 3 WebKit's local-file POST origin still requires the
                # private nonce; CORS must echo the exact accepted origin.
                self.assertEqual(http('/stop','POST',{'Origin':'file://'})[0],403)
                self.assertEqual(http('/stop','POST',{'Origin':'file://','X-AirTizen-Control':'1'})[0],403)
                self.assertEqual(http('/stop','POST',{'Origin':'file://','X-AirTizen-Control':token})[0],200)
                request=urllib.request.Request(BASE+'/start',method='POST',headers={'Origin':'file://','X-AirTizen-Control':token})
                with urllib.request.urlopen(request,timeout=5) as response:
                    self.assertEqual(response.headers['Access-Control-Allow-Origin'],'file://')
                    self.assertEqual(json.load(response)['service'],'running')
                with urllib.request.urlopen(urllib.request.Request(BASE+'/status',headers={'Origin':'null','X-AirTizen-Control':token}),timeout=5) as response:
                    self.assertEqual(response.headers['Access-Control-Allow-Origin'],'null')
                for bad in ('file:///untrusted','file://foreign','https://foreign.invalid'):
                    self.assertEqual(http(headers={'Origin':bad,'X-AirTizen-Control':token})[0],403)
                duplicate=('POST /stop HTTP/1.1\r\nHost: 127.0.0.1:45110\r\nOrigin: file://\r\nOrigin: null\r\nX-AirTizen-Control: '+token+'\r\nContent-Length: 0\r\n\r\n').encode()
                self.assertIn(b'403 Forbidden',wire(duplicate))
                with urllib.request.urlopen(urllib.request.Request(BASE+'/start',method='OPTIONS',headers={'Origin':'file://'}),timeout=5) as preflight:
                    self.assertEqual(preflight.status,204)
                    self.assertEqual(preflight.headers['Access-Control-Allow-Origin'],'file://')
                self.assertEqual(http(headers={'Origin':'https://foreign.invalid','X-AirTizen-Control':token})[0],403)
                with urllib.request.urlopen(urllib.request.Request(BASE+'/status',method='OPTIONS',headers={'Origin':'null'}),timeout=2) as preflight:
                    self.assertEqual(preflight.status,204)
                self.assertNotIn(token,json.dumps(http(headers={'X-AirTizen-Control':token})[1]))
            finally:
                process.terminate();process.wait(timeout=5)
            self.assertEqual(process.returncode,0)
        for invalid in ('','0'*63,'x'*64):
            result=subprocess.run([str(BINARY)],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,env=dict(os.environ,AIRTIZEN_CONTROL_TOKEN=invalid),timeout=5)
            self.assertNotEqual(result.returncode,0)


if __name__ == '__main__':
    unittest.main(verbosity=2)
