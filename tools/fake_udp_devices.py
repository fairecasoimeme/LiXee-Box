#!/usr/bin/env python3
"""Faux appareils UDP JSON pour tester le transport UDP des appareils IP.

  python tools/fake_udp_devices.py            # WiZ (38899) + Marstek Venus (30000)
  python tools/fake_udp_devices.py --drop 0.3 # perd 30 % des datagrammes (essais renvoyes)

- WiZ : getPilot, getSystemConfig, setPilot (state, dimming, temp, sceneId),
  reponse vers le port source de la requete, diffusion comprise.
- Marstek Venus E : Marstek.GetDevice, ES.GetStatus, Bat.GetStatus,
  ES.GetMode, EM.GetStatus, ES.SetMode ; id de la requete renvoye ; ne repond
  que si la requete vient du port 30000 (comme certaines Venus) ;
  methode inconnue : erreur JSON-RPC -32601.
Chaque requete et chaque reponse sont affichees.
"""
import argparse
import json
import random
import socket
import threading
import time

ap = argparse.ArgumentParser()
ap.add_argument('--drop', type=float, default=0.0, help='part des requetes ignorees (0 a 1)')
ap.add_argument('--any-src', action='store_true', help='Marstek : accepter tout port source')
args = ap.parse_args()

wiz = {'state': True, 'dimming': 60, 'temp': 2700, 'sceneId': 0, 'rssi': -55}
mst = {'mode': 'Auto', 'soc': 72, 'power': -350, 'passive': 0}
lock = threading.Lock()


def log(tag, addr, txt):
    print('%s %s %s:%d %s' % (time.strftime('%H:%M:%S'), tag, addr[0], addr[1], txt[:160]), flush=True)


def wiz_reply(req):
    m, p = req.get('method'), req.get('params') or {}
    if m == 'getPilot':
        with lock:
            r = {'mac': 'a8bb50000001', 'rssi': wiz['rssi'], 'src': '', 'state': wiz['state'],
                 'sceneId': wiz['sceneId'], 'dimming': wiz['dimming']}
            if not wiz['sceneId']:
                r['temp'] = wiz['temp']
        return {'method': m, 'env': 'pro', 'result': r}
    if m == 'getSystemConfig':
        return {'method': m, 'env': 'pro', 'result': {'mac': 'a8bb50000001', 'homeId': 1, 'roomId': 1,
                                                      'moduleName': 'ESP01_SHRGB1C_31', 'fwVersion': '1.22.0'}}
    if m == 'setPilot':
        with lock:
            for k in ('state', 'dimming', 'temp', 'sceneId'):
                if k in p:
                    wiz[k] = p[k]
            if 'temp' in p:
                wiz['sceneId'] = 0
            if 'dimming' in p and not 10 <= p['dimming'] <= 100:
                return {'method': m, 'env': 'pro', 'error': {'code': -32600, 'message': 'Invalid params'}}
        return {'method': m, 'env': 'pro', 'result': {'success': True}}
    return {'method': m, 'env': 'pro', 'error': {'code': -32601, 'message': 'Method not found'}}


def mst_reply(req):
    m, rid = req.get('method'), req.get('id', 0)
    p = req.get('params') or {}
    src = 'VenusE-24215edb178f'
    with lock:
        if m == 'Marstek.GetDevice':
            res = {'device': 'VenusE', 'ver': 154, 'ble_mac': '24215edb178f', 'wifi_mac': '24215edb1790',
                   'wifi_name': 'MAISON', 'ip': '0.0.0.0'}
        elif m == 'ES.GetStatus':
            res = {'id': 0, 'bat_soc': mst['soc'], 'bat_cap': 5120, 'pv_power': None, 'ongrid_power': mst['power'],
                   'offgrid_power': 0, 'total_pv_energy': 0, 'total_grid_output_energy': 2548,
                   'total_grid_input_energy': 3273, 'total_load_energy': 0}
        elif m == 'Bat.GetStatus':
            res = {'id': 0, 'soc': str(mst['soc']), 'charg_flag': True, 'dischrg_flag': True, 'bat_temp': 23.5,
                   'bat_capacity': int(5120 * mst['soc'] / 100), 'rated_capacity': 5120}
        elif m == 'ES.GetMode':
            res = {'id': 0, 'mode': mst['mode'], 'ongrid_power': mst['power'], 'offgrid_power': 0,
                   'bat_soc': mst['soc']}
        elif m == 'EM.GetStatus':
            res = {'id': 0, 'ct_state': 1, 'a_power': 410, 'b_power': 0, 'c_power': 0, 'total_power': 410,
                   'input_energy': 3086320, 'output_energy': 4487510}
        elif m == 'ES.SetMode':
            cfg = p.get('config') or {}
            mode = cfg.get('mode')
            if mode not in ('Auto', 'AI', 'Manual', 'Passive', 'UPS'):
                return {'id': rid, 'src': src, 'error': {'code': -32602, 'message': 'Invalid params'}}
            mst['mode'] = mode
            if mode == 'Passive':
                mst['power'] = int((cfg.get('passive_cfg') or {}).get('power', 0))
            res = {'id': 0, 'set_result': True}
        else:
            return {'id': rid, 'src': src, 'error': {'code': -32601, 'message': 'Method not found'}}
    return {'id': rid, 'src': src, 'result': res}


def serve(port, tag, handler, only_src=None):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.bind(('', port))
    print('%s : UDP %d' % (tag, port), flush=True)
    while True:
        data, addr = s.recvfrom(2048)
        txt = data.decode('utf-8', 'replace')
        log(tag + ' <', addr, txt)
        if args.drop and random.random() < args.drop:
            log(tag + ' x', addr, '(perdu)')
            continue
        if only_src and addr[1] != only_src:
            log(tag + ' x', addr, '(port source %d : ignore)' % addr[1])
            continue
        try:
            req = json.loads(txt)
        except ValueError:
            out = {'id': 0, 'src': tag, 'error': {'code': -32700, 'message': 'Parse error'}}
        else:
            out = handler(req)
        o = json.dumps(out, separators=(',', ':'))
        s.sendto(o.encode(), addr)
        log(tag + ' >', addr, o)


threading.Thread(target=serve, args=(38899, 'WiZ', wiz_reply), daemon=True).start()
threading.Thread(target=serve, args=(30000, 'Marstek', mst_reply, None if args.any_src else 30000),
                 daemon=True).start()
try:
    while True:
        time.sleep(3600)
except KeyboardInterrupt:
    pass
