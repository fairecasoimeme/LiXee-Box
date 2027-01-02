// ============================================================================
// Pages Zigbee - lot 3 du portage LiXee-Box
//
//   #devices       mesures des appareils (ex /statusDevices)
//   #device?ieee=  fiche d'un appareil (ex /configDevice?id=)
//   #dashboard     tableau de bord : jauges, batteries, valeurs (ex /dashboard)
//   #zigbee        config Zigbee : appareils (ex /configDevices) et
//                  coordinateur (ex /configZigbee) ; alias #configDevices,
//                  #configZigbee
//   #assistDevice  assistant d'appairage (ex /assistDevice)
//
// Donnees : /api/zigbee/* (contrat en tete de components/webserver/web_zigbee.cpp).
// Les valeurs arrivent deja formatees par le serveur selon le template
// (coefficient, type, mode TIC du ZLinky) : les pages ne font que l'affichage.
// ============================================================================

(function() {
  'use strict';

  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  // Fiches de la Synthese (v3.6) : valeurs lisibles plutot que brutes
  // (Marche / Arret au lieu de 01 / 00, virgule decimale) et quelques
  // libelles de modeles sans accent ou ambigus.
  var ST_LABELS = { 'On/Off': 'Marche / arr\u00eat', 'Etat': '\u00c9tat', 'Temperature': 'Temp\u00e9rature',
                    'Energie': '\u00c9nergie', 'Humidite': 'Humidit\u00e9' };
  function stLabel(s) {
    if (s.k === '0001_32') return 'Tension de la batterie';
    return ST_LABELS[s.n] || s.n;
  }
  function stVal(k, v) {
    if (v === '' || v == null) return '-';
    v = String(v);
    if (k === '0006_0') {
      if (/^0*1$/.test(v)) return 'Marche';
      if (/^0+$/.test(v)) return 'Arr\u00eat';
    }
    return v.replace(/^(-?\d+)\.(\d+)$/, '$1,$2');
  }

  // --------------------------------------------------------------------------
  // Outils communs
  // --------------------------------------------------------------------------

  var CSS =
    '<style>' +
    '.zb-card{background:var(--bs-body-bg);border:none;border-radius:12px;box-shadow:0 2px 8px rgba(0,0,0,.08);overflow:hidden}' +
    '.zb-head{padding:12px 16px;display:flex;align-items:center;gap:10px}' +
    '.zb-head a{color:var(--bs-body-color);text-decoration:none;font-weight:600;font-size:15px;display:flex;align-items:center;gap:10px;min-width:0;flex:1}' +
    '.zb-head a:hover{color:var(--bs-secondary-color)}' +
    '.zb-head img{height:48px;width:48px;object-fit:contain;flex-shrink:0}' +
    '.zb-name{overflow:hidden;text-overflow:ellipsis}' +
    '.pg-pill{display:inline-flex;align-items:center;gap:5px;white-space:nowrap;font-size:12px;font-weight:500;padding:3px 9px;border-radius:6px;' +
      'background:var(--bs-warning-bg-subtle);color:var(--bs-warning-text-emphasis)}' +
    '.pg-pill.pg-trip{background:var(--bs-danger-bg-subtle);color:var(--bs-danger-text-emphasis)}' +
    '.pg-item{border-top:1px solid var(--bs-border-color-translucent);padding:12px 0}' +
    '.pg-item .form-check-label{font-weight:500}' +
    '.pg-sub{font-size:12.5px;color:var(--bs-secondary-color);margin:2px 0 0 2.5em}' +
    '.pg-ctl{display:flex;align-items:center;gap:6px;flex-wrap:wrap;margin:8px 0 0 2.5em;font-size:13px}' +
    '.pg-ctl input[type=number]{width:84px}' +
    '.pg-ok{display:inline-flex;align-items:center;font-size:12px;font-weight:400;color:var(--bs-success-text-emphasis);' +
      'background:var(--bs-success-bg-subtle);border-radius:6px;padding:1px 7px;margin-left:6px;vertical-align:middle}' +
    '.pg-bad{font-size:12px;color:var(--bs-danger-text-emphasis)}' +
    '.zb-tag{margin-left:auto;display:inline-flex;align-items:center;gap:5px;flex-shrink:0;font-size:11px;font-weight:600;color:var(--bs-secondary-color);background:var(--bs-tertiary-bg);border-radius:10px;padding:3px 8px}' +
    '.zb-radio{display:inline-flex;cursor:help}.zb-radio svg{width:18px;height:18px;fill:#0F70B7}#zb-radio svg{width:20px;height:20px}.zb-radio:empty{display:none}' +
    '.zb-body{padding:8px 16px}' +
    '.zb-row{display:flex;justify-content:space-between;align-items:center;padding:8px 0;border-bottom:1px solid var(--bs-border-color);gap:8px}' +
    '.zb-row:last-child{border-bottom:none}' +
    '.zb-attr{color:var(--bs-secondary-color);font-size:13px;font-weight:500}' +
    '.zb-val{font-size:14px;font-weight:500;font-variant-numeric:tabular-nums;color:var(--bs-body-color);text-align:right;overflow-wrap:break-word}' +
    '.zb-unit{color:#adb5bd;font-size:12px;margin-left:4px}' +
    '.zb-actions{display:flex;flex-wrap:wrap;gap:8px;padding:12px 16px;background:var(--bs-tertiary-bg);border-top:1px solid var(--bs-border-color)}' +
    '.zb-actions:empty{display:none}' +
    '.zb-temps{display:flex;flex-wrap:wrap;gap:8px;width:100%}' +
    '.zb-temps .input-group{width:auto;flex-wrap:nowrap}' +
    '.zb-temps .zb-temp-val{max-width:80px}' +
    '.zb-cover{display:flex;align-items:center;gap:10px;width:100%}' +
    // Curseur natif en bleu LiXee, comme la Box : la barre de .form-range (gris
    // tres clair) ne se voyait pas sur le fond de la barre d'actions. Fond,
    // bordure et marge de style.css (tout <input>) neutralises.
    '.zb-cover input{flex:1;min-width:0;margin:0;padding:0;border:0;background:transparent;accent-color:#0F70B7;height:24px;cursor:pointer}' +
    '.zb-slide{width:150px;margin:0;padding:0;border:0;background:transparent;accent-color:#0F70B7;height:24px;cursor:pointer}' +
    '.zb-cover-val{font-family:"Courier New",monospace;font-size:13px;font-weight:600;min-width:44px;text-align:right}' +
    '.zb-changed{animation:zbFlash 2s ease-out}' +
    '@keyframes zbFlash{0%{background-color:rgba(255,193,7,.3)}100%{background-color:transparent}}' +
    '.zb-badge{color:#fff;padding:2px 8px;border-radius:4px;font-size:11px;font-family:monospace}' +
    '.zb-info td:first-child{font-weight:600;color:var(--bs-secondary-color);width:40%}' +
    '.zb-info td:last-child{font-variant-numeric:tabular-nums;text-align:right;overflow-wrap:anywhere}' +
    '.zb-gauge{height:150px}' +
    // Page Zigbee (configDevices / configZigbee de la LiXee-Box)
    '.zbc-cont{padding:8px}' +
    '.zbc-card{background:var(--bs-body-bg);border:none;border-radius:12px;box-shadow:0 2px 8px rgba(0,0,0,.08);transition:transform .2s,box-shadow .2s;overflow:hidden;height:100%;display:flex;flex-direction:column}' +
    '.zbc-card:hover{transform:translateY(-2px);box-shadow:0 4px 16px rgba(0,0,0,.12)}' +
    '.zbc-head{background:var(--bs-body-bg);padding:12px 16px;display:flex;align-items:center;gap:8px}' +
    '.zbc-head a{color:var(--bs-body-color);text-decoration:none;font-weight:600;font-size:14px;display:flex;align-items:center;flex:1;min-width:0}' +
    '.zbc-head a:hover{color:var(--bs-secondary-color);opacity:.95}' +
    '.zbc-head img{height:64px;margin-right:8px;flex-shrink:0}' +
    '.zbc-body{padding:12px 16px;flex:1;display:flex;flex-direction:column}' +
    '.zbc-body table td{padding:6px 4px;border:none}' +
    '.zbc-k{color:var(--bs-secondary-color);font-weight:500}' +
    '.zbc-v{font-variant-numeric:tabular-nums;text-align:right;overflow-wrap:anywhere}' +
    '.zbc-v a{cursor:pointer;color:inherit}' +
    '.zbc-btns{display:flex;flex-wrap:wrap;gap:6px;padding-top:12px;border-top:1px solid var(--bs-border-color)}' +
    '.zbc-btns .btn{padding:6px 10px;display:inline-flex;align-items:center;justify-content:center}' +
    '.zbc-btns .btn svg{width:16px;height:16px;flex-shrink:0}' +
    '@media(max-width:576px){.zbc-card{border-radius:10px}.zbc-head{padding:10px 12px}.zbc-head a{font-size:13px}.zbc-btns{justify-content:center}.zbc-btns .btn{padding:5px 8px}.zbc-btns .btn svg{width:14px;height:14px}}' +
    '</style>';

  // Icone "Minuterie" (timer-outline) du catalogue des groupes d'actions (agicons.js)
  var SVG_TIMER = '<svg width="14" height="14" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true"><path d="M12,20A7,7 0 0,1 5,13A7,7 0 0,1 12,6A7,7 0 0,1 19,13A7,7 0 0,1 12,20M19.03,7.39L20.45,5.97C20,5.46 19.55,5 19.04,4.56L17.62,6C16.07,4.74 14.12,4 12,4A9,9 0 0,0 3,13A9,9 0 0,0 12,22C17,22 21,17.97 21,13C21,10.88 20.26,8.93 19.03,7.39M11,14H13V8H11M15,1H9V3H15V1Z"/></svg>';

  // --------------------------------------------------------------------------
  // Minuterie et protections des prises (/api/plugguard, plug_guard.h)
  // --------------------------------------------------------------------------

  function pgDur(sec) {
    if (sec < 60) return sec + ' s';
    var m = Math.ceil(sec / 60);
    if (m < 60) return m + ' min';
    return Math.floor(m / 60) + ' h ' + ('0' + (m % 60)).slice(-2);
  }

  /** Texte de l'etat (pastille), '' si rien en cours. */
  function pgPill(st, short) {
    if (!st) return '';
    if (st.tripped) return '<span class="pg-pill pg-trip">' + SVG_TIMER + (short ? 'Coup\u00e9 (puissance)' : 'Coup\u00e9 par la protection de puissance') + '</span>';
    if (st.offIn >= 0) return '<span class="pg-pill">' + SVG_TIMER + (short ? 'Arr\u00eat dans ' : 'Arr\u00eat automatique dans ') + pgDur(st.offIn) + '</span>';
    if (st.onIn >= 0) return '<span class="pg-pill">' + SVG_TIMER + (short ? 'Rallumage dans ' : 'Rallumage automatique dans ') + pgDur(st.onIn) + '</span>';
    return '';
  }

  function pgHasOnOff(d) { return (d.states || []).some(function(x) { return x.cl === 6 && x.at === 0; }); }
  function pgHasPower(d) { return (d.states || []).some(function(x) { return x.cl === 0x0B04 && x.at === 0x050B; }); }

  var PG_DEF = { offOn: false, offMin: 30, onOn: false, onMin: 1, pwrOn: false, maxW: 2500, maxS: 10, notify: true };

  // Champ du formulaire -> [cle de cfg, min, max, message] (nombres) ou [cle] (cases)
  var PG_FIELDS = {
    'pg-off': ['offOn'], 'pg-on': ['onOn'], 'pg-pwr': ['pwrOn'], 'pg-notify': ['notify'],
    'pg-offmin': ['offMin', 1, 1440, 'De 1 \u00e0 1440 min'], 'pg-onmin': ['onMin', 1, 1440, 'De 1 \u00e0 1440 min'],
    'pg-maxw': ['maxW', 1, 25000, 'De 1 \u00e0 25000 W'], 'pg-maxs': ['maxS', 1, 300, 'De 1 \u00e0 300 s']
  };

  function pgFormHtml(d, g) {
    var c = $.extend({}, PG_DEF, g.cfg || {});
    function sw(id, on, label) {
      return '<div class="form-check form-switch m-0"><input class="form-check-input" type="checkbox" role="switch" id="' + id + '"' +
        (on ? ' checked' : '') + '><label class="form-check-label" for="' + id + '">' + label + '</label></div>';
    }
    var h = '<div class="pg-item" style="border-top:none;padding-top:0">' + sw('pg-off', c.offOn, 'Arr\u00eat automatique') +
        '<div class="pg-sub">\u00c9teint l\u2019appareil apr\u00e8s un temps allum\u00e9 ; d\u00e9compte relanc\u00e9 \u00e0 chaque allumage.</div>' +
        '<div class="pg-ctl">apr\u00e8s <input type="number" class="form-control form-control-sm" id="pg-offmin" min="1" max="1440" value="' + c.offMin + '"> min</div></div>' +
      '<div class="pg-item">' + sw('pg-on', c.onOn, 'Rallumage automatique') +
        '<div class="pg-sub">Rallume l\u2019appareil apr\u00e8s un temps \u00e9teint (red\u00e9marrer une box internet\u2026). Jamais apr\u00e8s une coupure par la protection.</div>' +
        '<div class="pg-ctl">apr\u00e8s <input type="number" class="form-control form-control-sm" id="pg-onmin" min="1" max="1440" value="' + c.onMin + '"> min</div></div>';
    if (pgHasPower(d)) {
      h += '<div class="pg-item">' + sw('pg-pwr', c.pwrOn, 'Protection de puissance') +
        '<div class="pg-sub" id="pg-power">' + (g.power >= 0 ? 'Puissance mesur\u00e9e : ' + g.power + ' W' : 'Puissance pas encore re\u00e7ue') + '</div>' +
        '<div class="pg-ctl">couper au-del\u00e0 de <input type="number" class="form-control form-control-sm" id="pg-maxw" min="1" max="25000" value="' + c.maxW + '"> W pendant ' +
          '<input type="number" class="form-control form-control-sm" id="pg-maxs" min="1" max="300" value="' + c.maxS + '" style="width:70px"> s</div>' +
        '<div class="pg-ctl"><div class="form-check m-0"><input class="form-check-input" type="checkbox" id="pg-notify"' + (c.notify ? ' checked' : '') + '>' +
          '<label class="form-check-label fw-normal" for="pg-notify">Me pr\u00e9venir (notification) quand elle coupe l\u2019appareil</label></div></div></div>';
    }
    if (g.zigbee) {
      h += '<div class="pg-item" id="pg-su-row"' + (g.startup >= 0 ? '' : ' style="display:none"') + '><div style="font-weight:500">Au retour du courant</div>' +
        '<div class="pg-sub" style="margin-left:0">R\u00e9glage enregistr\u00e9 dans l\u2019appareil lui-m\u00eame (Zigbee StartUpOnOff).</div>' +
        '<div class="pg-ctl" style="margin-left:0"><select class="form-select form-select-sm" id="pg-startup" style="width:170px">' +
          [[255, 'Dernier \u00e9tat'], [0, '\u00c9teinte'], [1, 'Allum\u00e9e'], [2, 'Invers\u00e9e']].map(function(o) {
            return '<option value="' + o[0] + '"' + (o[0] === g.startup ? ' selected' : '') + '>' + o[1] + '</option>';
          }).join('') + '</select></div></div>';
    }
    return h;
  }

  var SVG_ZB = '<svg width="13" height="13" viewBox="0 0 24 24" fill="currentColor"><path d="M11.988 0a11.85 11.85 0 00-8.617 3.696c7.02-.875 11.401-.583 13.289-.34 3.752.583 3.558 3.404 3.558 3.404L8.237 19.112c2.299.22 6.897.366 13.796-.631a11.86 11.86 0 001.912-6.469C23.945 5.374 18.595 0 11.988 0zm.232 4.31c-2.451-.014-5.772.146-9.963.723C.854 7.003.055 9.41.055 12.012.055 18.626 5.38 24 11.988 24c3.63 0 6.85-1.63 9.053-4.182-7.286.948-11.813.631-13.75.388-3.775-.56-3.557-3.404-3.557-3.404L15.691 4.474a38.635 38.635 0 00-3.471-.163Z"/></svg>';

  // Icones d'etat radio (Material Design, Apache 2.0) : signal-off, lan-disconnect, alert-circle
  var RADIO_PATHS = {
    0xE9: 'M18,3V16.18L21,19.18V3H18M4.28,5L3,6.27L10.73,14H8V21H11V14.27L13,16.27V21H16V19.27L19.73,23L21,21.72L4.28,5M13,9V11.18L16,14.18V9H13M3,18V21H6V18H3Z',
    0xD4: 'M4,1C2.89,1 2,1.89 2,3V7C2,8.11 2.89,9 4,9H1V11H13V9H10C11.11,9 12,8.11 12,7V3C12,1.89 11.11,1 10,1H4M4,3H10V7H4V3M14,13C12.89,13 12,13.89 12,15V19C12,20.11 12.89,21 14,21H11V23H23V21H20C21.11,21 22,20.11 22,19V15C22,13.89 21.11,13 20,13H14M3.88,13.46L2.46,14.88L4.59,17L2.46,19.12L3.88,20.54L6,18.41L8.12,20.54L9.54,19.12L7.41,17L9.54,14.88L8.12,13.46L6,15.59L3.88,13.46M14,15H20V19H14V15Z',
    0: 'M11,15H13V17H11V15M11,7H13V13H11V7M12,2C6.47,2 2,6.5 2,12A10,10 0 0,0 12,22A10,10 0 0,0 22,12A10,10 0 0,0 12,2M12,20A8,8 0 0,1 4,12A8,8 0 0,1 12,4A8,8 0 0,1 20,12A8,8 0 0,1 12,20Z'
  };

  function hex4(n) { return ('0000' + (Number(n) || 0).toString(16).toUpperCase()).slice(-4); }
  // LQI affiche comme la LiXee-Box : 2 chiffres hexadecimaux
  function hex2(n) { return ('00' + (Number(n) || 0).toString(16).toUpperCase()).slice(-2); }

  function radioLabel(code) {
    if (!code) return '';
    if (code === 0xE9) return 'Pas d\u2019accus\u00e9 de r\u00e9ception : appareil \u00e9teint, hors de port\u00e9e ou en veille';
    if (code === 0xD4) return 'Appareil injoignable, souvent d\u00fb \u00e0 une route cass\u00e9e';
    return '\u00c9chec de transmission radio';
  }

  // Pastille d'etat radio : vide si l'appareil est joignable. Infobulle de la
  // LiXee-Box (printRadioStatus) : cause, code, puis dernier contact
  function radioIcon(code, d) {
    if (!code) return '';
    var path = RADIO_PATHS[code] || RADIO_PATHS[0];
    var seen = d && (d.lastSeen > 1600000000 || d.ago >= 0) ? fmtSeen(d) : '';
    var tip = esc((d && d.ip ? 'Appareil IP injoignable' : radioLabel(code) + ' (code ' + hex2(code) + ')') +
                  (seen && seen !== '-' ? ' — dernier contact : ' + seen : ''));
    return '<span title="' + tip + '" aria-label="' + tip + '"><svg viewBox="0 0 24 24" aria-hidden="true"><path d="' + path + '"/></svg></span>';
  }

  function fmtAgo(s) {
    if (s == null || s < 0) return '-';
    if (s < 60) return 'il y a ' + s + ' s';
    if (s < 3600) return 'il y a ' + Math.floor(s / 60) + ' min';
    if (s < 86400) return 'il y a ' + Math.floor(s / 3600) + ' h';
    return 'il y a ' + Math.floor(s / 86400) + ' j';
  }

  function fmtSeen(d) {
    if (d.lastSeen > 1600000000) {
      var t = new Date(d.lastSeen * 1000);
      var p = function(n) { return ('0' + n).slice(-2); };
      return p(t.getDate()) + '/' + p(t.getMonth() + 1) + '/' + t.getFullYear() + ' ' + p(t.getHours()) + ':' + p(t.getMinutes());
    }
    return fmtAgo(d.ago);
  }

  // Champ Piece, avec les pieces deja saisies en suggestion
  function roomInput(id, value) {
    return '<input type="text" class="form-control" id="' + id + '" maxlength="32" list="' + id + '-list" autocomplete="off" ' +
      'placeholder="ex. Salon" value="' + esc(value || '') + '"><datalist id="' + id + '-list"></datalist>';
  }
  function roomSuggest(id) {
    $.getJSON('/api/zigbee/rooms').done(function(rooms) {
      $('#' + id + '-list').html((rooms || []).map(function(r) { return '<option value="' + esc(r) + '"></option>'; }).join(''));
    });
  }

  function devName(d) { return d.alias || d.model || d.ieee; }

  // Fiche de l'appareil, Zigbee ou LoRa (configDevice?id= de la LiXee-Box)
  function devLink(d) { return '#device?ieee=' + esc(d.ieee); }

  // Icone : modele, puis DeviceId, puis icone de la technologie (Zigbee ou
  // LoRa, celle du menu). Appareil IP : icone de son paquet, sinon modele,
  // sinon icone generique IP.
  // Icones des paquets (Bootstrap Icons, 16 px) : page Config > Modules et
  // appareils IP crees par un paquet (champ "icon" des listes d'appareils)
  var PKG_ICON_PATHS = {
    'cloud': '<path d="M4.406 3.342A5.53 5.53 0 0 1 8 2c2.69 0 4.923 2 5.166 4.579C14.758 6.804 16 8.137 16 9.773 16 11.569 14.502 13 12.687 13H3.781C1.708 13 0 11.366 0 9.318c0-1.763 1.266-3.223 2.942-3.593.143-.863.698-1.723 1.464-2.383m.653.757c-.757.653-1.153 1.44-1.153 2.056v.448l-.445.049C2.064 6.805 1 7.952 1 9.318 1 10.785 2.23 12 3.781 12h8.906C13.98 12 15 10.988 15 9.773c0-1.216-1.02-2.228-2.313-2.228h-.5v-.5C12.188 4.825 10.328 3 8 3a4.53 4.53 0 0 0-2.941 1.1z"/>',
    'cloud-sun': '<path d="M7 8a3.5 3.5 0 0 1 3.5 3.555.5.5 0 0 0 .624.492A1.503 1.503 0 0 1 13 13.5a1.5 1.5 0 0 1-1.5 1.5H3a2 2 0 1 1 .1-3.998.5.5 0 0 0 .51-.375A3.5 3.5 0 0 1 7 8m4.473 3a4.5 4.5 0 0 0-8.72-.99A3 3 0 0 0 3 16h8.5a2.5 2.5 0 0 0 0-5z"/><path d="M10.5 1.5a.5.5 0 0 0-1 0v1a.5.5 0 0 0 1 0zm3.743 1.964a.5.5 0 1 0-.707-.707l-.708.707a.5.5 0 0 0 .708.708zm-7.779-.707a.5.5 0 0 0-.707.707l.707.708a.5.5 0 1 0 .708-.708zm1.734 3.374a2 2 0 1 1 3.296 2.198q.3.423.516.898a3 3 0 1 0-4.84-3.225q.529.017 1.028.129m4.484 4.074c.6.215 1.125.59 1.522 1.072a.5.5 0 0 0 .039-.742l-.707-.707a.5.5 0 0 0-.854.377M14.5 6.5a.5.5 0 0 0 0 1h1a.5.5 0 0 0 0-1z"/>',
    'wind': '<path d="M12.5 2A2.5 2.5 0 0 0 10 4.5a.5.5 0 0 1-1 0A3.5 3.5 0 1 1 12.5 8H.5a.5.5 0 0 1 0-1h12a2.5 2.5 0 0 0 0-5m-7 1a1 1 0 0 0-1 1 .5.5 0 0 1-1 0 2 2 0 1 1 2 2h-5a.5.5 0 0 1 0-1h5a1 1 0 0 0 0-2M0 9.5A.5.5 0 0 1 .5 9h10.042a3 3 0 1 1-3 3 .5.5 0 0 1 1 0 2 2 0 1 0 2-2H.5a.5.5 0 0 1-.5-.5"/>',
    'tree': '<path d="M8.416.223a.5.5 0 0 0-.832 0l-3 4.5A.5.5 0 0 0 5 5.5h.098L3.076 8.735A.5.5 0 0 0 3.5 9.5h.191l-1.638 3.276a.5.5 0 0 0 .447.724H7V16h2v-2.5h4.5a.5.5 0 0 0 .447-.724L12.31 9.5h.191a.5.5 0 0 0 .424-.765L10.902 5.5H11a.5.5 0 0 0 .416-.777zM6.437 4.758A.5.5 0 0 0 6 4.5h-.066L8 1.401 10.066 4.5H10a.5.5 0 0 0-.424.765L11.598 8.5H11.5a.5.5 0 0 0-.447.724L12.69 12.5H3.309l1.638-3.276A.5.5 0 0 0 4.5 8.5h-.098l2.022-3.235a.5.5 0 0 0 .013-.507"/>',
    'stoplights': '<path d="M8 5a1.5 1.5 0 1 0 0-3 1.5 1.5 0 0 0 0 3m0 4a1.5 1.5 0 1 0 0-3 1.5 1.5 0 0 0 0 3m1.5 2.5a1.5 1.5 0 1 1-3 0 1.5 1.5 0 0 1 3 0"/><path d="M4 2a2 2 0 0 1 2-2h4a2 2 0 0 1 2 2h2c-.167.5-.8 1.6-2 2v2h2c-.167.5-.8 1.6-2 2v2h2c-.167.5-.8 1.6-2 2v1a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2v-1c-1.2-.4-1.833-1.5-2-2h2V8c-1.2-.4-1.833-1.5-2-2h2V4c-1.2-.4-1.833-1.5-2-2zm2-1a1 1 0 0 0-1 1v11a1 1 0 0 0 1 1h4a1 1 0 0 0 1-1V2a1 1 0 0 0-1-1z"/>',
    'router': '<path d="M5.525 3.025a3.5 3.5 0 0 1 4.95 0 .5.5 0 1 0 .707-.707 4.5 4.5 0 0 0-6.364 0 .5.5 0 0 0 .707.707"/><path d="M6.94 4.44a1.5 1.5 0 0 1 2.12 0 .5.5 0 0 0 .708-.708 2.5 2.5 0 0 0-3.536 0 .5.5 0 0 0 .707.707ZM2.5 11a.5.5 0 1 1 0-1 .5.5 0 0 1 0 1m4.5-.5a.5.5 0 1 0 1 0 .5.5 0 0 0-1 0m2.5.5a.5.5 0 1 1 0-1 .5.5 0 0 1 0 1m1.5-.5a.5.5 0 1 0 1 0 .5.5 0 0 0-1 0m2 0a.5.5 0 1 0 1 0 .5.5 0 0 0-1 0"/><path d="M2.974 2.342a.5.5 0 1 0-.948.316L3.806 8H1.5A1.5 1.5 0 0 0 0 9.5v2A1.5 1.5 0 0 0 1.5 13H2a.5.5 0 0 0 .5.5h2A.5.5 0 0 0 5 13h6a.5.5 0 0 0 .5.5h2a.5.5 0 0 0 .5-.5h.5a1.5 1.5 0 0 0 1.5-1.5v-2A1.5 1.5 0 0 0 14.5 8h-2.306l1.78-5.342a.5.5 0 1 0-.948-.316L11.14 8H4.86zM14.5 9a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-.5.5h-13a.5.5 0 0 1-.5-.5v-2a.5.5 0 0 1 .5-.5z"/><path d="M8.5 5.5a.5.5 0 1 1-1 0 .5.5 0 0 1 1 0"/>',
    'bolt': '<path d="M5.52.359A.5.5 0 0 1 6 0h4a.5.5 0 0 1 .474.658L8.694 6H12.5a.5.5 0 0 1 .395.807l-7 9a.5.5 0 0 1-.873-.454L6.823 9.5H3.5a.5.5 0 0 1-.48-.641zM6.374 1 4.168 8.5H7.5a.5.5 0 0 1 .478.647L6.78 13.04 11.478 7H8a.5.5 0 0 1-.474-.658L9.306 1z"/>',
    'sun': '<path d="M8 11a3 3 0 1 1 0-6 3 3 0 0 1 0 6m0 1a4 4 0 1 0 0-8 4 4 0 0 0 0 8M8 0a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-1 0v-2A.5.5 0 0 1 8 0m0 13a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-1 0v-2A.5.5 0 0 1 8 13m8-5a.5.5 0 0 1-.5.5h-2a.5.5 0 0 1 0-1h2a.5.5 0 0 1 .5.5M3 8a.5.5 0 0 1-.5.5h-2a.5.5 0 0 1 0-1h2A.5.5 0 0 1 3 8m10.657-5.657a.5.5 0 0 1 0 .707l-1.414 1.415a.5.5 0 1 1-.707-.708l1.414-1.414a.5.5 0 0 1 .707 0m-9.193 9.193a.5.5 0 0 1 0 .707L3.05 13.657a.5.5 0 0 1-.707-.707l1.414-1.414a.5.5 0 0 1 .707 0m9.193 2.121a.5.5 0 0 1-.707 0l-1.414-1.414a.5.5 0 0 1 .707-.707l1.414 1.414a.5.5 0 0 1 0 .707M4.464 4.465a.5.5 0 0 1-.707 0L2.343 3.05a.5.5 0 1 1 .707-.707l1.414 1.414a.5.5 0 0 1 0 .708"/>',
    'plug': '<path d="M6 0a.5.5 0 0 1 .5.5V3h3V.5a.5.5 0 0 1 1 0V3h1a.5.5 0 0 1 .5.5v3A3.5 3.5 0 0 1 8.5 10c-.002.434-.01.845-.04 1.22-.041.514-.126 1.003-.317 1.424a2.08 2.08 0 0 1-.97 1.028C6.725 13.9 6.169 14 5.5 14c-.998 0-1.61.33-1.974.718A1.92 1.92 0 0 0 3 16H2c0-.616.232-1.367.797-1.968C3.374 13.42 4.261 13 5.5 13c.581 0 .962-.088 1.218-.219.241-.123.4-.3.514-.55.121-.266.193-.621.23-1.09.027-.34.035-.718.037-1.141A3.5 3.5 0 0 1 4 6.5v-3a.5.5 0 0 1 .5-.5h1V.5A.5.5 0 0 1 6 0M5 4v2.5A2.5 2.5 0 0 0 7.5 9h1A2.5 2.5 0 0 0 11 6.5V4z"/>',
    'box': '<path d="M8.186 1.113a.5.5 0 0 0-.372 0L1.846 3.5 8 5.961 14.154 3.5zM15 4.239l-6.5 2.6v7.922l6.5-2.6V4.24zM7.5 14.762V6.838L1 4.239v7.923zM7.443.184a1.5 1.5 0 0 1 1.114 0l7.129 2.852A.5.5 0 0 1 16 3.5v8.662a1 1 0 0 1-.629.928l-7.185 2.874a.5.5 0 0 1-.372 0L.63 13.09a1 1 0 0 1-.63-.928V3.5a.5.5 0 0 1 .314-.464z"/>',
    // Logo Zendure (paquet zendure) : traits en currentColor, comme les remplissages
    'zendure': '<path fill="none" stroke="currentColor" stroke-width="1.26" d="M7.14 9.66A3.24 3.24 0 1 1 7.23 6.51L8.77 9.49A3.24 3.24 0 1 0 8.86 6.34"/><path d="M3.74 6.24h1.24V7.38h1.14V8.62H4.98V9.76H3.74V8.62H2.6V7.38h1.14z"/><path d="M9.89 7.38h3.51v1.24h-3.51z"/>'
  };
  window.LixeePkgIcons = PKG_ICON_PATHS;
  // Image de l'appareil : tuile grise de la page Modules, en SVG pour garder
  // les tailles des images de modele (48 px, 64 px, 32 px dans un titre)
  function pkgImg(name) {
    var p = PKG_ICON_PATHS[name];
    if (!p) return '';
    var svg = '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 48 48">' +
      '<rect width="48" height="48" rx="10" fill="#f1f3f5"/>' +
      '<g transform="translate(12 12) scale(1.5)" fill="#6c757d" color="#6c757d">' + p + '</g></svg>';
    return 'data:image/svg+xml,' + encodeURIComponent(svg);
  }

  function devIcon(d) {
    if (d.ip && d.icon && PKG_ICON_PATHS[d.icon]) return '<img src="' + pkgImg(d.icon) + '" alt="">';
    var a = 'img/icon_' + encodeURIComponent(d.model || '-') + '.png';
    if (d.ip) return '<img src="' + esc(a) + '" data-ip="1" onerror="window._zbImgErr(this)" alt="">';
    var b = 'img/icon_' + (Number(d.deviceId) || 0) + '.png';
    return '<img src="' + esc(a) + '" data-alt="' + esc(b) + '" data-fb="' + (d.lora ? 'lora' : 'zigbee') +
      '" onerror="window._zbImgErr(this)" alt="">';
  }
  // Meme chaine pour une icone SVG (carte du reseau) : sinon disque vide
  window._zbSvgImgErr = function(img) {
    var alt = img.getAttribute('data-alt');
    if (alt) { img.removeAttribute('data-alt'); img.setAttribute('href', alt); }
    else {
      // Ni icone du modele ni du DeviceId : logo Zigbee du menu, sinon module
      // generique (une initiale se confondait avec la pastille R / T)
      img.onerror = null;
      img.setAttribute('visibility', 'hidden');
      var NS = 'http://www.w3.org/2000/svg';
      var x = Number(img.getAttribute('x')) + 13, y = Number(img.getAttribute('y')) + 13;
      var logo = document.querySelector('.navbar a[href="#zigbee"] svg');
      if (logo) {
        var g = logo.cloneNode(true);
        g.removeAttribute('style');
        g.removeAttribute('class');
        g.setAttribute('x', x - 10); g.setAttribute('y', y - 10);
        g.setAttribute('width', 20); g.setAttribute('height', 20);
        g.setAttribute('fill', RADIO_ICON_COLOR);
        img.parentNode.insertBefore(g, img.nextSibling);
        return;
      }
      var box = document.createElementNS(NS, 'rect');
      box.setAttribute('x', x - 8); box.setAttribute('y', y - 10); box.setAttribute('width', 16); box.setAttribute('height', 20);
      box.setAttribute('rx', 3); box.setAttribute('fill', '#e9ecef'); box.setAttribute('stroke', '#6c757d'); box.setAttribute('stroke-width', 1.5);
      var led = document.createElementNS(NS, 'circle');
      led.setAttribute('cx', x); led.setAttribute('cy', y + 4); led.setAttribute('r', 2.5); led.setAttribute('fill', '#6c757d');
      var bar = document.createElementNS(NS, 'rect');
      bar.setAttribute('x', x - 4); bar.setAttribute('y', y - 6); bar.setAttribute('width', 8); bar.setAttribute('height', 4);
      bar.setAttribute('rx', 1); bar.setAttribute('fill', '#adb5bd');
      var ref = img.nextSibling;      // ordre garde : boitier, puis ecran et voyant par-dessus
      [box, bar, led].forEach(function(e) { img.parentNode.insertBefore(e, ref); });
    }
  };
  window._zbImgErr = function(img) {
    var alt = img.getAttribute('data-alt');
    if (alt) { img.removeAttribute('data-alt'); img.src = alt; return; }
    img.onerror = null;
    // Meme taille que l'image prevue (48 px sur les cartes, 32 px dans un titre)
    var px = (img.style.height && parseInt(img.style.height, 10)) || Number(img.getAttribute('height')) || 48;
    var fb = img.getAttribute('data-ip') ? window.LixeeIpIcon(px) : window.LixeeRadioIcon(img.getAttribute('data-fb'), px);
    if (fb) img.outerHTML = fb;
    else img.style.visibility = 'hidden';
  };
  // Icone par defaut d'un appareil Zigbee ou LoRa sans image : celle de son
  // entree de menu (Appareils > Zigbee / LoRa), en gris, dans un carre de px
  var RADIO_ICON_COLOR = '#8a9096';
  window.LixeeRadioIcon = function(kind, px) {
    var href = kind === 'lora' ? '#configLora' : kind === 'zigbee' ? '#zigbee' : '';
    var src = href && document.querySelector('.navbar a[href="' + href + '"] svg');
    if (!src) return '';
    px = px || 48;
    var g = src.cloneNode(true);
    var inner = Math.round(px * 0.6);
    g.removeAttribute('class');
    g.setAttribute('width', inner);
    g.setAttribute('height', inner);
    g.setAttribute('aria-hidden', 'true');
    g.style.cssText = 'width:' + inner + 'px;height:' + inner + 'px;';
    return '<span style="display:inline-flex;align-items:center;justify-content:center;flex-shrink:0;width:' + px +
      'px;height:' + px + 'px;color:' + RADIO_ICON_COLOR + ';fill:currentColor;">' + g.outerHTML + '</span>';
  };
  // Icone generique des appareils IP sans image de modele : boitier blanc au
  // trait gris (style des images d'appareils), ondes gravees, voyant vert
  window.LixeeIpIcon = function(px) {
    px = px || 48;
    return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="8 6 48 52" width="' + px + '" height="' + px +
      '" style="width:' + px + 'px;height:' + px + 'px;flex-shrink:0" aria-hidden="true">' +
      '<rect x="15" y="10" width="34" height="46" rx="7" fill="#fff" stroke="#8a9096" stroke-width="1.6"/>' +
      '<path d="M24 26a11 11 0 0 1 16 0" fill="none" stroke="#b8bec4" stroke-width="1.8" stroke-linecap="round"/>' +
      '<path d="M27.5 30a6 6 0 0 1 9 0" fill="none" stroke="#b8bec4" stroke-width="1.8" stroke-linecap="round"/>' +
      '<circle cx="32" cy="34" r="1.8" fill="#b8bec4"/>' +
      '<line x1="22" y1="46" x2="42" y2="46" stroke="#dee2e6" stroke-width="1.2"/>' +
      '<circle cx="32" cy="50" r="1.6" fill="#9bd1a5"/></svg>';
  };

  function errMsg(xhr, fallback) { return A.apiErrorText(xhr) || fallback || 'Erreur'; }
  function okMsg(r, fallback) { return (r && r.message) || fallback; }

  function post(url, obj) { return A.postJSON(url, obj); }

  function confirmPost(question, url, obj, done) {
    if (question && !confirm(question)) return;
    post(url, obj).done(function(r) {
      A.showAlert(esc(okMsg(r, 'Commande envoy\u00e9e')));
      if (done) done(r);
    }).fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); });
  }

  // Ouverture (%) d'un volet a partir de la position de levage ZCL (fermeture)
  function coverOpen(lift, cmd) {
    if (lift == null || lift < 0) return null;
    return (Number(cmd) === 252) ? lift : 100 - lift;
  }

  // Barre d'actions d'un appareil : boutons, curseurs pour les volets, puis
  // consignes (temperature + envoi) regroupees sur leur propre ligne
  function actionsHtml(d) {
    var h = '', temps = '';
    (d.actions || []).forEach(function(a) {
      if (a.cover || a.level) {
        // Volet : ouverture ; niveau (variateur, routeur solaire) : 0..100 %
        var o = a.level ? (d.level == null || d.level < 0 ? null : d.level) : coverOpen(d.cover, a.c);
        var lo = a.min != null ? a.min : 0, hi = a.max != null ? a.max : 100;
        h += '<div class="zb-cover"><span class="small text-muted fw-semibold">' + esc(a.n) + '</span>' +
          '<input type="range" class="zb-cover-range" min="' + lo + '" max="' + hi + '" step="1" value="' +
          (o == null ? lo : Math.min(Math.max(o, lo), hi)) + '" title="' + lo + ' \u00e0 ' + hi + ' %"' +
          ' data-ieee="' + esc(d.ieee) + '" data-i="' + a.i + '" data-c="' + a.c + '"' +
          (a.level ? ' data-level="1"' : '') + ' aria-label="' + esc(a.n) + '">' +
          '<span class="zb-cover-val">' + (o == null ? '–' : o + ' %') + '</span></div>';
      } else if (a.temp) {
        // Consigne : temperature choisie puis envoyee (valeur en 0,01 degC)
        var tv = (a.tv != null) ? a.tv / 100 : (a.v ? a.v / 100 : 20);
        temps += '<div class="input-group input-group-sm">' +
          '<span class="input-group-text">' + esc(a.n) + '</span>' +
          '<input type="number" class="form-control zb-temp-val" min="5" max="35" step="0.5" value="' + tv + '" aria-label="' + esc(a.n) + '">' +
          '<span class="input-group-text">&deg;C</span>' +
          '<button type="button" class="btn btn-primary zb-temp-send" data-ieee="' + esc(d.ieee) + '" data-i="' + a.i + '">Envoyer</button></div>';
      } else {
        h += '<button type="button" class="btn btn-sm btn-primary zb-act" data-ieee="' + esc(d.ieee) + '" data-i="' + a.i + '">' + esc(a.n) + '</button>';
      }
    });
    return h + (temps ? '<div class="zb-temps">' + temps + '</div>' : '');
  }

  // Gestionnaires delegues des actions, sur le conteneur de page (remplace a
  // chaque navigation : pas d'accumulation)
  function bindActions($root) {
    $root.off('.zbact');
    $root.on('click.zbact', '.zb-act', function() {
      var $b = $(this);
      $b.prop('disabled', true);
      post('/api/zigbee/action', { ieee: $b.attr('data-ieee'), index: Number($b.data('i')) })
        .done(function() { $b.removeClass('btn-primary').addClass('btn-success'); })
        .fail(function(xhr) { $b.removeClass('btn-primary').addClass('btn-danger'); A.showAlert(esc(errMsg(xhr)), 'danger'); })
        .always(function() {
          setTimeout(function() { $b.prop('disabled', false).removeClass('btn-success btn-danger').addClass('btn-primary'); }, 1200);
        });
    });
    $root.on('click.zbact', '.zb-temp-send', function() {
      var $b = $(this);
      var t = parseFloat(String($b.siblings('.zb-temp-val').val()).replace(',', '.'));
      if (!isFinite(t) || t < 5 || t > 35) { A.showAlert('Température invalide (5 à 35 °C)', 'danger'); return; }
      $b.prop('disabled', true);
      post('/api/zigbee/action', { ieee: $b.attr('data-ieee'), index: Number($b.data('i')), value: Math.round(t * 100) })
        .done(function() { $b.removeClass('btn-primary').addClass('btn-success'); })
        .fail(function(xhr) { $b.removeClass('btn-primary').addClass('btn-danger'); A.showAlert(esc(errMsg(xhr)), 'danger'); })
        .always(function() {
          setTimeout(function() { $b.prop('disabled', false).removeClass('btn-success btn-danger').addClass('btn-primary'); }, 1200);
        });
    });
    // Curseur de volet : commande envoyee au relachement seulement (pas a
    // chaque pas du glissement, qui inonderait la file Zigbee)
    $root.on('input.zbact', '.zb-cover-range', function() {
      $(this).next('.zb-cover-val').text(this.value + ' %');
    });
    $root.on('pointerdown.zbact', '.zb-cover-range', function() { $(this).data('drag', 1); });
    $root.on('pointerup.zbact', '.zb-cover-range', function() {
      var el = $(this);
      setTimeout(function() { el.removeData('drag'); }, 1500);
    });
    $root.on('change.zbact', '.zb-cover-range', function() {
      var $r = $(this);
      post('/api/zigbee/action', { ieee: $r.attr('data-ieee'), index: Number($r.data('i')), value: Number(this.value) })
        .fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); });
    });
  }

  // Recale les curseurs de volet sur la position reelle, et ceux de niveau
  // sur le niveau reel (sauf en manipulation)
  function syncCovers(ieee, lift, level) {
    $('.zb-cover-range[data-ieee="' + ieee + '"]').each(function() {
      var $r = $(this);
      if ($r.data('drag')) return;
      var o = $r.data('level') ? (level == null || level < 0 ? null : level) : coverOpen(lift, $r.data('c'));
      if (o == null) return;
      $r.val(o);
      $r.next('.zb-cover-val').text(o + ' %');
    });
  }

  function setText(el, v) {
    if (!el) return;
    if (el.textContent !== v) {
      el.textContent = v;
      el.classList.remove('zb-changed'); void el.offsetWidth; el.classList.add('zb-changed');
    }
  }

  // Barre d'actions et valeurs en direct reutilisees par les fiches des
  // appareils IP (page_ipdev.js)
  A.zbCard = { css: CSS, actionsHtml: actionsHtml, bindActions: bindActions, setText: setText, syncCovers: syncCovers };

  function masonry(sel) {
    if (typeof Masonry === 'undefined') return;
    var grid = document.querySelector(sel);
    if (!grid) return;
    try { new Masonry(grid, { itemSelector: '.zb-col', percentPosition: true }); } catch (e) {}
  }

  // --------------------------------------------------------------------------
  // #devices : mesures des appareils
  // --------------------------------------------------------------------------

  function pageDevices() {
    A.setContent(CSS +
      '<div class="container py-4">' +
        '<h4 style="font-weight:600;margin-bottom:20px;">Synth&egrave;se des appareils</h4>' +
        // Groupes d'actions (lot regles) : boutons affiches s'il en existe
        '<div id="ag-bar" class="mb-3"></div>' +
        '<div id="var-card" class="mb-3" style="display:none"></div>' +
        '<div class="row g-4" id="zb-grid"><div class="col-12 text-center p-3"><div class="spinner-border"></div></div></div>' +
      '</div>');
    if (window.LixeeActionGroups) window.LixeeActionGroups.renderBar('#ag-bar');
    var since = 0;
    // Variables cochees "Afficher sur la page Synthese" : commandes directes
    function varsCard() {
      if (!window.LixeeVars || $('#var-card').find(':focus').length) return;
      window.LixeeVars.load(function(list) {
        var shown = list.filter(function(v) { return v.show; });
        if (!shown.length) { $('#var-card').hide().empty(); return; }
        var h = '<div class="zb-card" style="max-width:420px"><div class="zb-head"><span class="zb-name" style="font-weight:600">Variables</span></div><div class="zb-body">';
        shown.forEach(function(v) {
          h += '<div class="zb-row" style="align-items:center"><span class="zb-attr">' + esc(v.name) + '</span><span>' +
            window.LixeeVars.control(v, 'vc') + '</span></div>';
        });
        $('#var-card').html(h + '</div></div>').show();
      });
    }
    if (window.LixeeVars) window.LixeeVars.bindControls($('#page-content').off('.vc'), 'vc', varsCard);
    varsCard();
    $.getJSON('/api/zigbee/cards').done(function(r) {
      since = r.now || 0;
      var devs = r.devices || [];
      if (!devs.length) {
        $('#zb-grid').html('<p class="col-12 text-muted">Aucun appareil pour l\'instant.</p>' +
          '<div class="col-12 text-center">' + addDeviceButtons() + '</div>');
        return;
      }
      var h = '';
      devs.forEach(function(d) {
        h += '<div class="col-12 col-md-6 col-lg-4 zb-col"><div class="zb-card">' +
          '<div class="zb-head"><a href="' + devLink(d) + '">' + devIcon(d) + '<span class="zb-name">' + esc(devName(d)) + '</span></a>' +
            (d.ip ? '<span class="zb-tag" title="Appareil IP (API HTTP locale) ' + esc(d.addr || '') + '">IP</span>'
             : d.lora ? '<span class="zb-tag" title="Re\u00e7u par radio LoRa 2.4 GHz">LoRa</span>'
                    : '<span class="zb-tag" title="Re\u00e7u par Zigbee">' + SVG_ZB + 'Zigbee</span>') +
            '<span class="zb-radio" id="zb-radio-' + esc(d.ieee) + '">' + radioIcon(d.radio, d) + '</span></div>' +
          '<div class="zb-body"><div class="pg-tile pt-2" id="pg-t-' + esc(d.ieee) + '" style="display:none"></div>';
        if (!d.tmpl) {
          h += '<div class="text-muted small py-2">Pas de template pour ce mod\u00e8le (' + esc(d.model || '?') + ')</div>';
        }
        (d.states || []).forEach(function(s) {
          h += '<div class="zb-row"><span class="zb-attr">' + esc(stLabel(s)) + '</span><span>' +
            '<span class="zb-val" id="zb-v-' + esc(d.ieee) + '-' + esc(s.k) + '">' + esc(stVal(s.k, s.v)) + '</span>' +
            '<span class="zb-unit">' + esc(s.u) + '</span></span></div>';
        });
        h += '</div><div class="zb-actions">' + actionsHtml(d) + '</div></div></div>';
      });
      $('#zb-grid').html(h);
      bindActions($('#page-content'));
      masonry('#zb-grid');
      pgTiles();
    }).fail(function() {
      $('#zb-grid').html('<div class="col-12"><div class="alert alert-danger">Erreur de chargement des appareils.</div></div>');
    });

    // Prises en compte a rebours ou coupees : pastille sous l'en-tete de la tuile
    var pgShown = {};
    function pgTiles() {
      $.ajax({ url: '/api/plugguard', dataType: 'json', global: false }).done(function(r) {
        var now = {};
        (r.plugs || []).forEach(function(p) {
          now[p.ieee] = 1;
          $('#pg-t-' + p.ieee).html(pgPill(p, true)).show();
        });
        Object.keys(pgShown).forEach(function(k) { if (!now[k]) $('#pg-t-' + k).hide().empty(); });
        pgShown = now;
      });
    }

    A.pageInterval(function() {
      pgTiles();
      varsCard();
      $.getJSON('/api/zigbee/values?since=' + since).done(function(r) {
        since = r.now || since;
        $.each(r.devices || {}, function(ieee, d) {
          $('#zb-radio-' + ieee).html(radioIcon(d.radio, d));
          $.each(d.v || {}, function(k, v) {
            setText(document.getElementById('zb-v-' + ieee + '-' + k), stVal(k, v));
          });
          syncCovers(ieee, d.cover, d.level);
        });
      });
    }, 5000);
  }

  // --------------------------------------------------------------------------
  // #device?ieee= : fiche d'un appareil
  // --------------------------------------------------------------------------

  function pageDevice() {
    var ieee = (A.params().ieee || A.params().id || '').toUpperCase();
    if (!/^[0-9A-F]{1,16}$/.test(ieee)) { window.location.hash = '#zigbee'; return; }

    A.setContent(CSS + '<div class="container py-4" id="zb-dev"><div class="text-center p-5"><div class="spinner-border"></div></div></div>');
    var cur = null;

    function info(d) {
      // Appareil IP : adresse, etat des releves HTTP
      if (d.ip) {
        var ago = d.ago >= 0 ? (d.ago < 60 ? 'il y a ' + d.ago + ' s' : 'il y a ' + Math.round(d.ago / 60) + ' min') : 'jamais';
        var ir = [
          ['Adresse', (d.addr || '-') + (d.port && d.port !== 80 ? ':' + d.port : '')],
          ['Fabricant', d.manufacturer || '-'],
          ['Mod\u00e8le', d.model || '-'],
          ['Template', d.template || '-'],
          ['\u00c9tat', d.online ? 'En ligne' : (d.polls ? 'Injoignable' + (d.lastError ? ' (' + d.lastError + ')' : '') : 'En attente')],
          ['Dernier relev\u00e9 r\u00e9ussi', ago],
          ['Relev\u00e9s', d.polls + ' dont ' + d.errors + ' en \u00e9chec, toutes les ' + d.interval + ' s'],
          ['Endpoint Matter', d.matterEndpoint >= 0 ? d.matterEndpoint : '-'],
          ['Statut', d.status || '-']
        ];
        var ih = '<table class="table table-sm zb-info">';
        ir.forEach(function(r) { ih += '<tr><td>' + esc(r[0]) + '</td><td>' + esc(r[1]) + '</td></tr>'; });
        return ih + '</table><a class="small" href="#ipDevices">G\u00e9rer les appareils IP</a>';
      }
      // Emetteur LoRa (comme la LiXee-Box) : ni adresse courte, ni endpoint,
      // ni LQI (metrique Zigbee) ; la qualite du lien se lit sur RSSI / SNR
      if (d.lora) {
        var lr = [
          ['Fabricant', d.manufacturer || '-'],
          ['Mod\u00e8le', d.model || (d.identified ? '-' : 'identification en cours\u2026')],
          ['Device ID', d.deviceId ? hex4(d.deviceId) : '-'],
          ['Version logicielle', d.swVersion || '-'],
          ['Derni\u00e8re activit\u00e9', fmtSeen(d)],
          ['RSSI', Math.round(d.rssi) + ' dBm'],
          ['SNR', Math.round(d.snr) + ' dB'],
          ['Trames', d.rx + ' re\u00e7ues / ' + d.missed + ' perdues'],
          ['Endpoint Matter', d.matterEndpoint >= 0 ? d.matterEndpoint : '-'],
          ['Statut', d.status || '-']
        ];
        if (d.zlinky) lr.splice(5, 0, ['Mode TIC', d.linkyMode >= 0 ? d.linkyMode : 'inconnu']);
        var lh = '<table class="table table-sm zb-info">';
        lr.forEach(function(r) { lh += '<tr><td>' + esc(r[0]) + '</td><td>' + esc(r[1]) + '</td></tr>'; });
        return lh + '</table>';
      }
      var rows = [
        ['Adresse courte', hex4(d.short)],
        ['Fabricant', d.manufacturer || '-'],
        ['Mod\u00e8le', d.model || '-'],
        ['Device ID', hex4(d.deviceId)],
        ['Endpoint', d.endpoint],
        ['Profil', hex4(d.profile)],
        ['Version logicielle', d.swVersion || '-'],
        ['Derni\u00e8re activit\u00e9', fmtSeen(d)],
        ['LQI', hex2(d.lqi)],
        ['\u00c9tat radio', d.radio ? radioLabel(d.radio) + ' (' + d.radio.toString(16).toUpperCase() + ')' : 'OK'],
        ['Bind / reporting envoy\u00e9s', d.configured ? 'Oui' : 'Non'],
        ['Endpoint Matter', (d.matterEndpoint >= 0 ? d.matterEndpoint : '-') +
          (d.matterWays || []).map(function(w) { return ', voie ' + w[0] + ' : ' + w[1]; }).join('')],
        ['Statut', d.status || '-'],
        ['Clusters entrants', (d.inClusters || []).join(' ') || '-'],
        ['Clusters sortants', (d.outClusters || []).join(' ') || '-']
      ];
      // Appareil a plusieurs endpoints (routeur Ztriac 1/3/4...) : endpoint
      // principal, puis les clusters endpoint par endpoint
      var eps = d.endpoints || [];
      if (eps.length > 1) {
        var others = eps.filter(function(e) { return !e.main; }).map(function(e) { return e.ep; });
        rows[3][1] = rows[3][1] + ' (endpoint ' + d.endpoint + ')';
        rows[4][1] = d.endpoint + ' (principal) ; autres : ' + others.join(', ');
        rows.splice(rows.length - 2, 2);
        eps.forEach(function(e) {
          rows.push(['Endpoint ' + e.ep + ' (Device ID 0x' + e.deviceId + ')',
            'entrants : ' + ((e['in'] || []).join(' ') || '-') + ' — sortants : ' + ((e.out || []).join(' ') || '-')]);
        });
      }
      if (d.zlinky) rows.splice(9, 0, ['Mode TIC', d.linkyMode >= 0 ? d.linkyMode : 'inconnu']);
      var h = '<table class="table table-sm zb-info">';
      rows.forEach(function(r) { h += '<tr><td>' + esc(r[0]) + '</td><td>' + esc(r[1]) + '</td></tr>'; });
      return h + '</table>';
    }

    function statesTable(d) {
      var list = (d.states || []).filter(function(s) { return s.inMode; });
      if (!list.length) return '<p class="text-muted">' + (d.tmpl ? 'Aucun attribut.' :
        (d.lora && !d.identified ? 'Template appliqu\u00e9 apr\u00e8s l\u2019identification de l\u2019\u00e9metteur (prochaines trames).' :
         'Pas de template pour ce mod\u00e8le.')) + '</p>';
      if (d.lora) {
        // Rien d'inscriptible en LoRa : lecture a la demande (POLL) par ligne
        var lh = '<div class="table-responsive"><table class="table table-sm align-middle" style="font-size:13px;">' +
          '<thead><tr><th>Nom</th><th>Valeur</th><th>Unit\u00e9</th><th></th></tr></thead><tbody>';
        list.forEach(function(s) {
          lh += '<tr' + (s.vis ? '' : ' class="text-muted" title="Non affich\u00e9 sur la page Synth\u00e8se"') + '>' +
            '<td>' + esc(s.n) + '</td>' +
            '<td style="font-variant-numeric:tabular-nums;"><span id="zb-s-' + s.i + '" title="Brut : ' + esc(s.raw) + '">' + esc(s.v === '' ? '-' : s.v) + '</span></td>' +
            '<td>' + esc(s.u) + '</td>' +
            '<td><button class="btn btn-sm btn-outline-info zb-poll" aria-label="Lire la valeur" data-i="' + s.i + '" title="Lire (POLL)">&#8635;</button></td></tr>';
        });
        return lh + '</tbody></table></div>';
      }
      var h = '<div class="table-responsive"><table class="table table-sm align-middle" style="font-size:13px;">' +
        '<thead><tr><th>Nom</th><th>Cluster</th><th>Attribut</th><th>Mfr</th><th>Valeur</th><th>Unit\u00e9</th><th></th></tr></thead><tbody>';
      list.forEach(function(s) {
        var id = 'zb-s-' + s.i;
        h += '<tr' + (s.vis ? '' : ' class="text-muted" title="Non affich\u00e9 sur la page Synth\u00e8se"') + '>' +
          '<td>' + esc(s.n) + '</td>' +
          '<td><span class="zb-badge" style="background:#0d6efd;">' + hex4(s.cl) + '</span></td>' +
          '<td><span class="zb-badge" style="background:#6c757d;">' + hex4(s.at) + '</span></td>' +
          '<td>' + (s.mfr ? '<span class="zb-badge" style="background:#dc3545;">' + hex4(s.mfr) + '</span>' : '-') + '</td>' +
          '<td style="font-variant-numeric:tabular-nums;">' +
            (s.w && s.rmin != null
              // Curseur (modele : "jauge": "slider") : valeur envoyee au relachement
              ? '<div class="d-flex align-items-center gap-2"><input type="range" class="zb-slide" data-i="' + s.i + '" min="' + s.rmin + '" max="' + s.rmax +
                  '" step="' + (s.rmax - s.rmin >= 1000 ? 100 : 1) + '" value="' + esc(parseFloat(s.v) || s.rmin) + '"><span id="' + id + '">' + esc(s.v === '' ? '-' : s.v) + '</span></div>'
              : s.w ? '<input type="text" class="form-control form-control-sm d-inline-block" style="width:110px;" id="' + id + '" value="' + esc(s.v) + '">'
                 : '<span id="' + id + '" title="Brut : ' + esc(s.raw) + '">' + esc(s.v === '' ? '-' : s.v) + '</span>') +
          '</td><td>' + esc(s.u) + '</td><td class="text-nowrap">' +
            '<button class="btn btn-sm btn-outline-info zb-read" data-i="' + s.i + '">Lire</button>' +
            (s.w && s.rmin == null ? ' <button class="btn btn-sm btn-outline-success zb-write" data-i="' + s.i + '">\u00c9crire</button>' : '') +
          '</td></tr>';
      });
      return h + '</tbody></table></div>';
    }

    function rawTable(d) {
      var h = '<table class="table table-sm" style="font-size:12px;"><thead><tr><th>Cluster</th><th>Attribut</th><th>Hexa</th><th>Texte</th><th>Type</th><th>\u00c2ge</th></tr></thead><tbody>';
      (d.raw || []).forEach(function(r) {
        h += '<tr><td>' + hex4(r.cl) + '</td><td>' + hex4(r.at) + ' (' + r.at + ')</td><td style="font-family:monospace;word-break:break-all;">' + esc(r.v) +
          '</td><td>' + esc(r.txt) + '</td><td>' + (r.zt ? '0x' + ('0' + r.zt.toString(16)).slice(-2).toUpperCase() : '-') + '</td><td>' + fmtAgo(r.age) + '</td></tr>';
      });
      return h + '</tbody></table>';
    }

    function render(d) {
      cur = d;
      var title = esc(devName(d));
      var list = d.lora ? ['#configLora', 'Appareils LoRa'] : d.ip ? ['#ipDevices', 'Appareils IP'] : ['#zigbee', 'Appareils Zigbee'];
      var h =
        '<nav aria-label="Fil d’Ariane" class="small mb-2"><a href="' + list[0] + '">' + list[1] + '</a>' +
          ' <span class="text-muted">&rsaquo; ' + title + '</span></nav>' +
        '<div class="zb-card p-4 mb-4">' +
          '<div class="d-flex flex-wrap align-items-center gap-3 mb-3 pb-3 border-bottom">' +
            '<div class="zb-head p-0" style="flex:1;min-width:240px;">' + devIcon(d) +
              '<div><div id="zb-title" class="h4 mb-0">' + title +
                ' <button class="btn btn-sm btn-link text-muted" id="zb-edit" title="Modifier le nom">&#9998;</button></div>' +
              '<div class="text-muted small">' + (d.ip ? 'Identifiant' : 'MAC') + ' : ' + esc(d.ieee) + '</div>' +
              '<div id="zb-room" class="text-muted small">Pi\u00e8ce : ' + (esc(d.room || '') || 'aucune') +
                ' <button class="btn btn-sm btn-link text-muted p-0" id="zb-room-edit" title="Modifier la pi\u00e8ce">&#9998;</button></div></div>' +
              '<span class="zb-radio ms-2" id="zb-radio">' + radioIcon(d.radio, d) + '</span></div>' +
            '<div class="d-flex flex-wrap gap-2">' +
              // Appareil IP ou LoRa : ni lecture Basic, ni bind/reporting, ni
              // redecouverte Zigbee (boutons sans effet sur eux)
              (d.lora ? '' : d.ip ? (d.ha ? '<button class="btn btn-outline-warning btn-sm" id="zb-discover">D\u00e9couverte MQTT</button>' : '') :
                '<button class="btn btn-outline-warning btn-sm" id="zb-refresh" title="Relire fabricant, mod\u00e8le et version">Rafra\u00eechir</button>' +
                '<button class="btn btn-outline-secondary btn-sm" id="zb-config" title="Renvoyer bind et reporting du template">Reconfigurer</button>' +
                '<button class="btn btn-outline-secondary btn-sm" id="zb-rediscover" title="Relire endpoints, Device ID, profil et clusters">Redécouvrir</button>' +
                (d.ha ? '<button class="btn btn-outline-warning btn-sm" id="zb-discover">D\u00e9couverte MQTT</button>' : '')) +
              '<button class="btn btn-outline-danger btn-sm" id="zb-delete">Supprimer</button>' +
            '</div>' +
          '</div>' +
          '<h5>Informations g\u00e9n\u00e9rales</h5><div id="zb-info">' + info(d) + '</div>' +
          '<h5 class="mt-4">Attributs</h5><div id="zb-states">' + statesTable(d) + '</div>' +
          ((d.actions || []).length || d.ir ? '<h5 class="mt-4" id="zb-actions-h"' + ((d.actions || []).length ? '' : ' style="display:none;"') + '>Actions</h5>' +
            '<div class="zb-actions rounded" id="zb-actions">' + actionsHtml(d) + '</div>' : '') +
          (d.ir ? '<h5 class="mt-4">T\u00e9l\u00e9commande infrarouge</h5><div id="zb-ir" class="zb-actions rounded p-3"></div>' : '') +
          (pgHasOnOff(d) && !d.lora ? '<div class="d-flex align-items-center justify-content-between flex-wrap gap-2 mt-4 mb-2">' +
            '<h5 class="m-0">Minuterie et protections</h5><span id="pg-pill"></span></div><div id="pg-box"><div class="spinner-border spinner-border-sm"></div></div>' : '') +
          '<details class="mt-4"><summary class="fw-semibold">Valeurs brutes re\u00e7ues</summary><div id="zb-raw" class="mt-2">' + rawTable(d) + '</div></details>' +
        '</div>';
      $('#zb-dev').html(h);
      bindActions($('#page-content'));
      if (d.ir) irPanel(d.ieee);
      if (pgHasOnOff(d) && !d.lora) pgLoad(true);
    }

    // Minuterie et protections : formulaire construit une fois, etat rafraichi
    var pgTried = false;
    var pgSaved = null, pgWant = null;                 // reglages acceptes par la box / voulus
    var pgQueue = $.Deferred().resolve().promise();    // envois l'un apres l'autre
    function pgLoad(first) {
      $.getJSON('/api/plugguard', { ieee: ieee }).done(function(g) {
        if (first) {
          $('#pg-box').html(pgFormHtml(cur, g));
          pgSaved = $.extend({}, PG_DEF, g.cfg || {});
          pgWant = $.extend({}, pgSaved);
        }
        $('#pg-pill').html(pgPill(g, false));
        if (g.power >= 0) $('#pg-power').text('Puissance mesur\u00e9e : ' + g.power + ' W');
        if (g.zigbee) {
          if (g.startup >= 0) {
            $('#pg-su-row').show();
            var $s = $('#pg-startup');
            if (document.activeElement !== $s[0] && !$s.data('busy')) $s.val(String(g.startup));
          } else if (first && !pgTried) {
            // Valeur inconnue : lecture demandee, la ligne n'apparait que si la prise repond
            pgTried = true;
            post('/api/plugguard', { op: 'startup', ieee: ieee });
            setTimeout(function() { pgLoad(false); }, 2500);
          }
        }
      }).fail(function() { if (first) $('#pg-box').html('<div class="text-muted small">R\u00e9glages indisponibles.</div>'); });
    }

    // Mise a jour sans reconstruire la page (champs en cours de saisie intacts)
    function update(d) {
      cur = d;
      $('#zb-radio').html(radioIcon(d.radio, d));
      $('#zb-info').html(info(d));
      (d.states || []).forEach(function(s) {
        var sl = document.querySelector('.zb-slide[data-i="' + s.i + '"]');
        if (sl && !sl.dataset.edit && document.activeElement !== sl && s.v !== '') sl.value = parseFloat(s.v) || sl.value;
        var el = document.getElementById('zb-s-' + s.i);
        if (!el) return;
        if (el.tagName === 'INPUT') {
          if (document.activeElement !== el && el.value !== s.v && !el.dataset.edit) el.value = s.v;
        } else {
          setText(el, s.v === '' ? '-' : s.v);
          el.title = 'Brut : ' + s.raw;
        }
      });
      $('#zb-raw').html(rawTable(d));
      syncCovers(d.ieee, d.cover, d.level);
    }

    function load(first) {
      $.getJSON('/api/zigbee/device?ieee=' + ieee).done(function(d) {
        if (first) render(d); else update(d);
      }).fail(function(xhr) {
        if (first) $('#zb-dev').html('<div class="alert alert-danger">' + esc(errMsg(xhr, 'Appareil introuvable')) + '</div>' +
          '<a class="btn btn-primary" href="#zigbee">Liste des appareils</a>');
      });
    }

    var $c = $('#page-content');
    $c.off('.zbdev');
    $c.on('input.zbdev', 'input[id^="zb-s-"]', function() { this.dataset.edit = '1'; });
    $c.on('click.zbdev', '.zb-read', function() {
      var s = cur && cur.states[Number($(this).data('i'))];
      if (!s) return;
      var $b = $(this).prop('disabled', true);
      post('/api/zigbee/read', { ieee: ieee, cluster: s.cl, attr: s.at, mfr: s.mfr })
        .done(function() { setTimeout(function() { load(false); }, 1500); })
        .fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); })
        .always(function() { setTimeout(function() { $b.prop('disabled', false); }, 1500); });
    });
    $c.on('click.zbdev', '.zb-poll', function() {
      var s = cur && cur.states[Number($(this).data('i'))];
      if (!s || !cur.lora) return;
      var $b = $(this).prop('disabled', true);
      post('/api/lora/poll', { slot: cur.slot, cluster: hex4(s.cl), attr: hex4(s.at) })
        .done(function() {
          A.showAlert('Lecture demand\u00e9e : r\u00e9ponse \u00e0 la prochaine trame de l\u2019\u00e9metteur');
          // La requete part dans la fenetre ouverte apres un uplink : relire la fiche un moment
          var n = 0, t = setInterval(function() { load(false); if (++n >= 6) { clearInterval(t); $b.prop('disabled', false); } }, 5000);
        })
        .fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); $b.prop('disabled', false); });
    });
    $c.on('click.zbdev', '.zb-write', function() {
      var s = cur && cur.states[Number($(this).data('i'))];
      if (!s) return;
      var el = document.getElementById('zb-s-' + s.i);
      var val = $.trim(el.value);
      // La page divise par le coefficient, comme la LiXee-Box : le serveur
      // recoit la valeur brute de l'attribut
      if (s.coef && s.coef !== 1) {
        var f = parseFloat(val.replace(',', '.'));
        if (isNaN(f)) { A.showAlert('Valeur num\u00e9rique attendue', 'warning'); return; }
        val = String(Math.round(f / s.coef));
      }
      var $b = $(this).prop('disabled', true);
      post('/api/zigbee/write', { ieee: ieee, cluster: s.cl, attr: s.at, type: s.wt, value: val, mfr: s.mfr })
        .done(function() {
          A.showAlert('\u00c9criture envoy\u00e9e');
          delete el.dataset.edit;
          setTimeout(function() { post('/api/zigbee/read', { ieee: ieee, cluster: s.cl, attr: s.at, mfr: s.mfr }); }, 600);
          setTimeout(function() { load(false); }, 2500);
        })
        .fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); })
        .always(function() { $b.prop('disabled', false); });
    });
    // Curseur d'une mesure reglable : affichage en direct, ecriture au relachement
    $c.on('input.zbdev', '.zb-slide', function() {
      var el = document.getElementById('zb-s-' + $(this).data('i'));
      if (el) setText(el, this.value);
      this.dataset.edit = '1';
    });
    $c.on('change.zbdev', '.zb-slide', function() {
      var s = cur && cur.states[Number($(this).data('i'))], sl = this;
      if (!s) return;
      var val = sl.value;
      if (s.coef && s.coef !== 1) val = String(Math.round(parseFloat(val) / s.coef));
      post('/api/zigbee/write', { ieee: ieee, cluster: s.cl, attr: s.at, type: s.wt, value: val, mfr: s.mfr })
        .done(function() { setTimeout(function() { delete sl.dataset.edit; load(false); }, 1500); })
        .fail(function(xhr) { delete sl.dataset.edit; A.showAlert(esc(errMsg(xhr)), 'danger'); });
    });
    $c.on('click.zbdev', '#zb-edit', function() {
      var name = (cur && cur.alias) || '';
      $('#zb-title').html('<div class="input-group input-group-sm" style="max-width:320px;">' +
        '<input type="text" class="form-control" id="zb-alias" maxlength="32" value="' + esc(name) + '" placeholder="Nom de l\'appareil">' +
        '<button class="btn btn-success" id="zb-alias-save">&#10003;</button><button class="btn btn-secondary" id="zb-alias-cancel">&#10005;</button></div>');
      $('#zb-alias').focus().select();
    });
    $c.on('keydown.zbdev', '#zb-alias', function(e) {
      if (e.key === 'Enter') { e.preventDefault(); $('#zb-alias-save').click(); }
      if (e.key === 'Escape') { e.preventDefault(); $('#zb-alias-cancel').click(); }
    });
    $c.on('click.zbdev', '#zb-alias-cancel', function() { render(cur); });
    $c.on('click.zbdev', '#zb-alias-save', function() {
      var alias = $.trim($('#zb-alias').val());
      post('/api/zigbee/alias', { ieee: ieee, alias: alias }).done(function() {
        cur.alias = alias;
        render(cur);
        A.showAlert('Nom enregistr\u00e9');
      }).fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); });
    });
    $c.on('click.zbdev', '#zb-room-edit', function() {
      $('#zb-room').html('<div class="input-group input-group-sm mt-1" style="max-width:320px;">' + roomInput('zb-room-in', cur && cur.room) +
        '<button class="btn btn-success" id="zb-room-save">&#10003;</button><button class="btn btn-secondary" id="zb-room-cancel">&#10005;</button></div>');
      roomSuggest('zb-room-in');
      $('#zb-room-in').focus().select();
    });
    $c.on('keydown.zbdev', '#zb-room-in', function(e) {
      if (e.key === 'Enter') { e.preventDefault(); $('#zb-room-save').click(); }
      if (e.key === 'Escape') { e.preventDefault(); $('#zb-room-cancel').click(); }
    });
    $c.on('click.zbdev', '#zb-room-cancel', function() { render(cur); });
    $c.on('click.zbdev', '#zb-room-save', function() {
      var room = $.trim($('#zb-room-in').val());
      post('/api/zigbee/room', { ieee: ieee, room: room }).done(function() {
        cur.room = room;
        render(cur);
        A.showAlert('Pi\u00e8ce enregistr\u00e9e');
      }).fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); });
    });
    $c.on('click.zbdev', '#zb-refresh', function() {
      confirmPost(null, '/api/zigbee/refresh', { ieee: ieee }, function() { setTimeout(function() { load(false); }, 2000); });
    });
    $c.on('click.zbdev', '#zb-config', function() {
      confirmPost('Renvoyer le bind et la configuration du reporting \u00e0 l\'appareil ?', '/api/zigbee/configure', { ieee: ieee });
    });
    $c.on('click.zbdev', '#zb-rediscover', function() {
      confirmPost('Relire les endpoints et le Device ID de l\'appareil ? La configuration (template, bind, reporting) sera ensuite relancée.\n\n' +
        'Appareil sur pile : réveillez-le (appui sur son bouton) juste avant.',
        '/api/zigbee/rediscover', { ieee: ieee }, function() {
          // Reponses en quelques secondes (300 ms par endpoint, puis lecture Basic)
          setTimeout(function() { load(false); }, 3000);
          setTimeout(function() { load(false); }, 8000);
        });
    });
    $c.on('click.zbdev', '#zb-discover', function() {
      confirmPost(null, '/api/zigbee/discover', { ieee: ieee });
    });
    $c.on('click.zbdev', '#zb-delete', function() {
      if (cur && cur.lora) {
        confirmPost('Supprimer cet appareil LoRa et son appairage ?', '/api/lora/remove', { slot: cur.slot },
          function() { window.location.hash = '#configLora'; });
        return;
      }
      confirmPost('Supprimer cet appareil ? Il quittera le r\u00e9seau Zigbee et ses donn\u00e9es seront effac\u00e9es.',
        '/api/zigbee/delete', { ieee: ieee }, function() { window.location.hash = '#zigbee'; });
    });

    // Minuterie et protections : chaque changement est enregistre (#148). Une case
    // des le clic, un nombre quand on quitte le champ ou sur Entree (et 0,7 s apres
    // le dernier clic sur ses fleches, champ garde). Envois l'un apres l'autre : pgWant porte
    // tous les changements voulus, pgSaved ce que la box a accepte.
    function pgMark($el, html) {
      var $at = $el.is('[type=number]') ? $el.closest('.pg-ctl') : $el.closest('.form-check');
      $at.find('.pg-ok, .pg-bad').remove();
      if (html) $at.append(html);
      return $at;
    }
    function pgSave($el) {
      var f = PG_FIELDS[$el.attr('id')];
      if (!f) return;
      var key = f[0], v;
      if (f.length > 1) {
        v = Number($el.val());
        if ($el.val() === '' || !(v >= f[1] && v <= f[2])) {
          $el.addClass('is-invalid');
          pgMark($el, '<span class="pg-bad">' + f[3] + ' : non enregistr\u00e9</span>');
          return;
        }
        $el.removeClass('is-invalid');
      } else {
        v = $el.is(':checked');
      }
      pgMark($el, '');
      pgWant[key] = v;
      var cfg = $.extend({}, pgWant);
      var run = function() {
        return post('/api/plugguard', { op: 'save', ieee: ieee, cfg: cfg })
          .done(function() {
            pgSaved = $.extend({}, cfg);
            var $ok = $('<span class="pg-ok">\u2713 Enregistr\u00e9</span>');
            pgMark($el, $ok);
            setTimeout(function() { $ok.fadeOut(300, function() { $ok.remove(); }); }, 3000);
            pgLoad(false);
          })
          .fail(function(xhr) {
            // Refuse ou box injoignable : le champ reprend la valeur enregistree
            pgWant[key] = pgSaved[key];
            if (f.length > 1) $el.val(pgSaved[key]); else $el.prop('checked', !!pgSaved[key]);
            A.showAlert(esc(errMsg(xhr)), 'danger');
          })
          .then(null, function() { return $.Deferred().resolve(); });
      };
      pgQueue = pgQueue.then(run, run);
    }
    $c.on('change.zbdev', '#pg-box input', function() {
      var $el = $(this);
      clearTimeout($el.data('pgT'));
      // Fleches du champ (focus garde) : un seul envoi apres le dernier clic
      if (!$el.is('[type=number]') || document.activeElement !== this) { pgSave($el); return; }
      $el.data('pgT', setTimeout(function() { pgSave($el); }, 700));
    });
    $c.on('keydown.zbdev', '#pg-box input[type=number]', function(e) {
      if (e.key === 'Enter') { e.preventDefault(); this.blur(); }      // la sortie du champ enregistre
    });
    $c.on('change.zbdev', '#pg-startup', function() {
      var $s = $(this).data('busy', 1);
      post('/api/plugguard', { op: 'startup', ieee: ieee, value: Number($s.val()) })
        .done(function() { A.showAlert('R\u00e9glage envoy\u00e9 \u00e0 la prise'); })
        .fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); })
        .always(function() { setTimeout(function() { $s.data('busy', 0); pgLoad(false); }, 2500); });
    });

    load(true);
    A.pageInterval(function() { load(false); if (cur && pgHasOnOff(cur) && !cur.lora) pgLoad(false); }, 5000);
  }

  // --------------------------------------------------------------------------
  // #dashboard : jauges, batteries et valeurs des templates
  // --------------------------------------------------------------------------

  var GAUGE_LIBS = ['js/raphael-min.js', 'js/justgage.min.js'];

  function num(v) { var f = parseFloat(String(v).replace(',', '.')); return isNaN(f) ? 0 : f; }

  function pageDashboard() {
    A.setContent(CSS +
      '<div class="container py-4"><h4>Tableau de bord</h4>' +
        '<div class="row g-4" id="zb-dash"><div class="col-12 text-center p-3"><div class="spinner-border"></div></div></div>' +
      '</div>');
    var gauges = {};      // id -> JustGage
    var since = 0;

    function build(r) {
      since = r.now || 0;
      var h = '', specs = [];
      (r.devices || []).forEach(function(d) {
        var items = (d.states || []).filter(function(s) { return s.j === 'gauge' || s.j === 'battery' || s.j === 'text'; });
        var acts = d.actions || [];
        if (!items.length && !acts.length) return;
        h += '<div class="col-12 col-md-6 col-xl-4 zb-col"><div class="zb-card p-3">' +
          '<h5 class="d-flex align-items-center gap-2">' + devIcon(d).replace('<img ', '<img style="height:32px;width:32px;object-fit:contain;" ') +
          '<a href="' + devLink(d) + '" class="text-reset text-decoration-none">' + esc(d.alias || ('@Mac : ' + d.ieee)) + '</a></h5>' +
          '<div class="row g-2">';
        items.forEach(function(s) {
          var id = 'zb-g-' + d.ieee + '-' + s.k;
          if (s.j === 'text') {
            h += '<div class="col-12 text-center small">' + esc(s.n) + '<br><span id="' + id + '" style="font-size:24px;font-family:Courier New,monospace;">' +
              esc(s.v === '' ? '-' : s.v) + '</span>&nbsp;' + esc(s.u) + '</div>';
          } else {
            h += '<div class="col-6 text-center"><div id="' + id + '" class="zb-gauge"></div><div class="small" style="margin-top:-20px;">' + esc(s.n) + '</div></div>';
            specs.push({ id: id, s: s });
          }
        });
        h += '</div>' + (acts.length ? '<div class="zb-actions mt-3 rounded">' + actionsHtml(d) + '</div>' : '') + '</div></div>';
      });
      if (!h) h = '<p class="col-12 text-muted">Aucune donn\u00e9e de tableau de bord pour l\'instant.</p>';
      $('#zb-dash').html(h);
      bindActions($('#page-content'));

      specs.forEach(function(g) {
        var s = g.s, v = num(s.v), max = Number(s.max) || 100, min = Number(s.min) || 0;
        if (typeof JustGage === 'undefined') {
          $('#' + g.id).html('<div style="font-size:24px;font-weight:bold;padding-top:50px;">' + esc(s.v === '' ? '-' : s.v + ' ' + s.u) + '</div>');
          return;
        }
        try {
          var tc = A.themeColors();
          var opt = {
            id: g.id, value: Math.min(Math.max(v, min), max), min: min, max: max,
            label: s.u, relativeGaugeSize: true, gaugeWidthScale: 0.6, decimals: (v % 1) ? 1 : 0,
            valueFontColor: tc.gaugeValue, labelFontColor: tc.gaugeLabel, gaugeColor: tc.gaugeBg
          };
          if (s.j === 'battery') opt.levelColors = ['#dc3545', '#f9c802', '#28a745'];
          else opt.pointer = true;
          gauges[g.id] = new JustGage(opt);
        } catch (e) { console.log('JustGage :', e); }
      });
      masonry('#zb-dash');
    }

    A.loadScripts(GAUGE_LIBS)
      .catch(function(e) { console.log('Jauges indisponibles :', e.message); })
      .then(function() { return $.getJSON('/api/zigbee/cards'); })
      .then(build, function() {
        $('#zb-dash').html('<div class="col-12"><div class="alert alert-danger">Erreur de chargement.</div></div>');
      });

    A.pageInterval(function() {
      $.getJSON('/api/zigbee/values?since=' + since).done(function(r) {
        since = r.now || since;
        $.each(r.devices || {}, function(ieee, d) {
          $.each(d.v || {}, function(k, v) {
            var id = 'zb-g-' + ieee + '-' + k;
            var g = gauges[id];
            if (g) { try { g.refresh(num(v)); } catch (e) {} }
            else setText(document.getElementById(id), v === '' ? '-' : v);
          });
          syncCovers(ieee, d.cover, d.level);
        });
      });
    }, 5000);
  }

  // --------------------------------------------------------------------------
  // #zigbee : appareils (ex /configDevices) et coordinateur (ex /configZigbee)
  // --------------------------------------------------------------------------

  // Icones de la LiXee-Box (Bootstrap Icons / Feather, MIT)
  var ICO = {
    devices: '<svg xmlns="http://www.w3.org/2000/svg" style="width:16px;" width="16" height="16" fill="currentColor" viewBox="0 0 16 16"><path d="M5.5 2A3.5 3.5 0 0 0 2 5.5v5A3.5 3.5 0 0 0 5.5 14h5a3.5 3.5 0 0 0 3.5-3.5V8a.5.5 0 0 1 1 0v2.5a4.5 4.5 0 0 1-4.5 4.5h-5A4.5 4.5 0 0 1 1 10.5v-5A4.5 4.5 0 0 1 5.5 1H8a.5.5 0 0 1 0 1z"/><path d="M16 3a3 3 0 1 1-6 0 3 3 0 0 1 6 0"/></svg>',
    config: '<svg xmlns="http://www.w3.org/2000/svg" style="width:16px;" width="16" height="16" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="3"></circle><path d="M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 0 1 0 2.83 2 2 0 0 1-2.83 0l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 0 1-2 2 2 2 0 0 1-2-2v-.09A1.65 1.65 0 0 0 9 19.4a1.65 1.65 0 0 0-1.82.33l-.06.06a2 2 0 0 1-2.83 0 2 2 0 0 1 0-2.83l.06-.06a1.65 1.65 0 0 0 .33-1.82 1.65 1.65 0 0 0-1.51-1H3a2 2 0 0 1-2-2 2 2 0 0 1 2-2h.09A1.65 1.65 0 0 0 4.6 9a1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 0 1 0-2.83 2 2 0 0 1 2.83 0l.06.06a1.65 1.65 0 0 0 1.82.33H9a1.65 1.65 0 0 0 1-1.51V3a2 2 0 0 1 2-2 2 2 0 0 1 2 2v.09a1.65 1.65 0 0 0 1 1.51 1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 0 0 1 2.83 0 2 2 0 0 1 0 2.83l-.06.06a1.65 1.65 0 0 0-.33 1.82V9a1.65 1.65 0 0 0 1.51 1H21a2 2 0 0 1 2 2 2 2 0 0 1-2 2h-.09a1.65 1.65 0 0 0-1.51 1z"></path></svg>',
    plus: '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" viewBox="0 0 16 16"><path d="M8 15A7 7 0 1 1 8 1a7 7 0 0 1 0 14m0 1A8 8 0 1 0 8 0a8 8 0 0 0 0 16"/><path d="M8 4a.5.5 0 0 1 .5.5v3h3a.5.5 0 0 1 0 1h-3v3a.5.5 0 0 1-1 0v-3h-3a.5.5 0 0 1 0-1h3v-3A.5.5 0 0 1 8 4"/></svg>',
    refresh: '<svg xmlns="http://www.w3.org/2000/svg" style="width:16px;" width="16" height="16" fill="currentColor" viewBox="0 0 16 16"><path fill-rule="evenodd" d="M8 3a5 5 0 1 0 4.546 2.914.5.5 0 0 1 .908-.417A6 6 0 1 1 8 2z"/><path d="M8 4.466V.534a.25.25 0 0 1 .41-.192l2.36 1.966c.12.1.12.284 0 .384L8.41 4.658A.25.25 0 0 1 8 4.466"/></svg>',
    card: '<svg xmlns="http://www.w3.org/2000/svg" fill="currentColor" viewBox="0 0 16 16"><path d="M14.5 3a.5.5 0 0 1 .5.5v9a.5.5 0 0 1-.5.5h-13a.5.5 0 0 1-.5-.5v-9a.5.5 0 0 1 .5-.5zm-13-1A1.5 1.5 0 0 0 0 3.5v9A1.5 1.5 0 0 0 1.5 14h13a1.5 1.5 0 0 0 1.5-1.5v-9A1.5 1.5 0 0 0 14.5 2z"/><path d="M5 8a.5.5 0 0 1 .5-.5h7a.5.5 0 0 1 0 1h-7A.5.5 0 0 1 5 8m0-2.5a.5.5 0 0 1 .5-.5h7a.5.5 0 0 1 0 1h-7a.5.5 0 0 1-.5-.5m0 5a.5.5 0 0 1 .5-.5h7a.5.5 0 0 1 0 1h-7a.5.5 0 0 1-.5-.5m-1-5a.5.5 0 1 1-1 0 .5.5 0 0 1 1 0M4 8a.5.5 0 1 1-1 0 .5.5 0 0 1 1 0m0 2.5a.5.5 0 1 1-1 0 .5.5 0 0 1 1 0"/></svg>',
    mqtt: '<svg viewBox="0 0 24 24" xmlns="http://www.w3.org/2000/svg" fill="currentColor"><path d="M10.657 23.994h-9.45A1.212 1.212 0 0 1 0 22.788v-9.18h0.071c5.784 0 10.504 4.65 10.586 10.386Zm7.606 0h-4.045C14.135 16.246 7.795 9.977 0 9.942V6.038h0.071c9.983 0 18.121 8.044 18.192 17.956Zm4.53 0h-0.97C21.754 12.071 11.995 2.407 0 2.372v-1.16C0 0.55 0.544 0.006 1.207 0.006h7.64C15.733 2.49 21.257 7.789 24 14.508v8.291c0 0.663 -0.544 1.195 -1.207 1.195ZM16.713 0.006h6.092A1.19 1.19 0 0 1 24 1.2v5.914c-0.91 -1.242 -2.046 -2.65 -3.158 -3.762C19.588 2.11 18.122 0.987 16.714 0.005Z"/></svg>',
    ota: '<svg xmlns="http://www.w3.org/2000/svg" style="width:16px;" width="16" height="16" fill="currentColor" viewBox="0 0 16 16"><path fill-rule="evenodd" d="M7.646 10.854a.5.5 0 0 0 .708 0l2-2a.5.5 0 0 0-.708-.708L8.5 9.293V5.5a.5.5 0 0 0-1 0v3.793L6.354 8.146a.5.5 0 1 0-.708.708z"/><path d="M4.406 3.342A5.53 5.53 0 0 1 8 2c2.69 0 4.923 2 5.166 4.579C14.758 6.804 16 8.137 16 9.773 16 11.569 14.502 13 12.687 13H3.781C1.708 13 0 11.366 0 9.318c0-1.763 1.266-3.223 2.942-3.593.143-.863.698-1.723 1.464-2.383"/></svg>',
    network: '<svg xmlns="http://www.w3.org/2000/svg" style="width:16px;" width="16" height="16" viewBox="0 0 16 16" fill="currentColor" stroke="currentColor"><line x1="8" y1="8" x2="3" y2="3" stroke-width="1.2"/><line x1="8" y1="8" x2="13" y2="4" stroke-width="1.2"/><line x1="8" y1="8" x2="4" y2="13" stroke-width="1.2"/><line x1="8" y1="8" x2="13" y2="12" stroke-width="1.2"/><circle cx="8" cy="8" r="2.5"/><circle cx="3" cy="3" r="1.6"/><circle cx="13" cy="4" r="1.6"/><circle cx="4" cy="13" r="1.6"/><circle cx="13" cy="12" r="1.6"/></svg>',
    trash: '<svg xmlns="http://www.w3.org/2000/svg" fill="currentColor" viewBox="0 0 16 16"><path d="M5.5 5.5A.5.5 0 0 1 6 6v6a.5.5 0 0 1-1 0V6a.5.5 0 0 1 .5-.5m2.5 0a.5.5 0 0 1 .5.5v6a.5.5 0 0 1-1 0V6a.5.5 0 0 1 .5-.5m3 .5a.5.5 0 0 0-1 0v6a.5.5 0 0 0 1 0z"/><path d="M14.5 3a1 1 0 0 1-1 1H13v9a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V4h-.5a1 1 0 0 1-1-1V2a1 1 0 0 1 1-1H6a1 1 0 0 1 1-1h2a1 1 0 0 1 1 1h3.5a1 1 0 0 1 1 1zM4.118 4 4 4.059V13a1 1 0 0 0 1 1h6a1 1 0 0 0 1-1V4.059L11.882 4zM2.5 3h11V2h-11z"/></svg>'
  };

  // Memes icones pour les pages Appareils IP (page_ipdev.js)
  A.zbCard.ico = ICO;
  A.zbCard.devIcon = devIcon;

  // Mise en page (lot UI-3) : titre de la vue, onglets avec les icones des
  // anciens boutons (Appareils / Config / Console / Reseau), contenu dessous
  function pageZigbee(tabArg) {
    var tab = tabArg || A.params().tab || 'devices';
    A.setContent(CSS +
      '<div class="container py-4">' +
        '<div id="zb-head"></div>' +
        A.uiSubnav([
          ['devices', '#zigbee?tab=devices', ICO.devices, 'Appareils'],
          ['coordinator', '#zigbee?tab=coordinator', ICO.config, 'Config'],
          ['console', '#logs', ICO.refresh, 'Console'],
          ['network', '#zigbee?tab=network', ICO.network, 'Réseau']
        ], tab) +
        '<div id="zb-tab"></div>' +
      '</div>');
    if (tab === 'coordinator') coordinatorTab();
    else if (tab === 'console') consoleTab();
    else if (tab === 'network') networkTab();
    else devicesTab();
  }

  // Titre de la vue courante, au-dessus des onglets ; right : actions a droite
  function zbHead(title, right) {
    $('#zb-head').html(A.uiHeader(title, right || ''));
  }

  // --------------------------------------------------------------------------
  // Carte du reseau : tables de voisinage du coordinateur et des routeurs
  // (/api/zigbee/network), analyse a la demande
  // --------------------------------------------------------------------------

  var NET_TYPE = ['Coordinateur', 'Routeur', 'Terminal', 'Inconnu'];

  function lqiColor(q) { return q >= 150 ? '#198754' : (q >= 80 ? '#fd7e14' : '#dc3545'); }

  function networkTab() {
    zbHead('Réseau Zigbee');
    $('#zb-tab').html(
      '<p class="small text-muted mb-2">Tables de voisinage du coordinateur et de chaque routeur : qui entend qui, ' +
        'et avec quelle qualité de lien (LQI, 0 à 255). Ce n\'est pas forcément le chemin emprunté par les trames. ' +
        'Les appareils sur pile ne sont pas interrogés : ils apparaissent par leur parent.</p>' +
      '<div class="d-flex flex-wrap gap-3 mb-2 align-items-center">' +
        '<button class="btn btn-sm btn-primary" id="zn-scan">Analyser le réseau</button>' +
        '<div class="form-check form-switch m-0"><input class="form-check-input" type="checkbox" id="zn-all">' +
          '<label class="form-check-label small" for="zn-all">Tous les voisins</label></div>' +
        '<span id="zn-status" class="small"></span>' +
      '</div>' +
      '<div id="zn-graph" class="mb-3"></div>' +
      '<div id="zn-table"></div>');
    var running = false, cur = null, focus = null;
    function draw() { if (cur && cur.state !== 'idle') renderNetwork(cur, $('#zn-all').is(':checked'), focus); }
    function load() {
      if (!$('#zn-graph').length) return;
      $.getJSON('/api/zigbee/network').done(function(d) {
        running = d.state === 'running';
        $('#zn-scan').prop('disabled', running);
        var when = d.startedEpoch ? new Date(d.startedEpoch * 1000).toLocaleString() : '';
        $('#zn-status').html(d.state === 'idle' ? 'Aucune analyse depuis le démarrage.' :
          running ? '<span class="spinner-border spinner-border-sm"></span> Analyse en cours : ' + d.queried + ' / ' + d.toQuery + ' appareil(s) interrogé(s), ' + d.duration + ' s' :
          'Analyse du ' + esc(when) + ' : ' + d.nodes.length + ' appareil(s), ' + d.links.length + ' lien(s), en ' + d.duration + ' s');
        cur = d;
        draw();
      });
    }
    $('#zn-scan').on('click', function() {
      $(this).prop('disabled', true);
      post('/api/zigbee/cmd', { cmd: 'NetworkScan' }).then(load, function(xhr) {
        $('#zn-scan').prop('disabled', false);
        A.showAlert(esc(errMsg(xhr)), 'danger');
      });
    });
    $('#zn-all').on('change', draw);
    // Clic sur un appareil (graphe ou tableau) : ses liens, les autres estompes
    $('#zb-tab').on('click', '[data-sa]', function() {
      var sa = Number($(this).attr('data-sa'));
      focus = focus === sa ? null : sa;
      draw();
    });
    load();
    A.pageInterval(function() { if (running) load(); }, 2000);
  }

  function fmtAgo(s) {
    if (s == null || s < 0) return '-';
    if (s < 60) return s + ' s';
    if (s < 3600) return Math.round(s / 60) + ' min';
    if (s < 172800) return Math.round(s / 3600) + ' h';
    return Math.round(s / 86400) + ' j';
  }

  function renderNetwork(d, showAll, focus) {
    var nodes = d.nodes || [], links = d.links || [];
    var byAddr = {};
    nodes.forEach(function(n) { byAddr[n.short] = n; n.adj = []; n.kids = []; n.up = null; n.depthL = null; });
    // Liens non orientes : qualite vue de chaque cote
    var pairs = {};
    links.forEach(function(l) {
      if (!byAddr[l.from] || !byAddr[l.to] || l.from === l.to) return;
      var a = Math.min(l.from, l.to), b = Math.max(l.from, l.to), k = a + '-' + b;
      var p = pairs[k] || (pairs[k] = { a: a, b: b, q: {}, parent: false });
      p.q[l.from] = l.lqi;
      if (l.rel === 0 || l.rel === 1) p.parent = true;
    });
    Object.keys(pairs).forEach(function(k) {
      var p = pairs[k];
      p.lqi = Math.max(p.q[p.a] || 0, p.q[p.b] || 0);
      byAddr[p.a].adj.push(p); byAddr[p.b].adj.push(p);
    });
    function other(p, n) { return byAddr[p.a === n.short ? p.b : p.a]; }

    // Nombre de sauts depuis le coordinateur (un terminal ne relaie pas), puis
    // rattachement de chaque appareil a son meilleur parent possible au saut
    // precedent : lien parent / enfant declare d'abord, sinon meilleur LQI
    var root = nodes.filter(function(n) { return n.type === 0; })[0];
    if (root) {
      root.depthL = 0;
      var queue = [root];
      while (queue.length) {
        var n = queue.shift();
        if (n.type === 2 && n !== root) continue;
        n.adj.forEach(function(p) {
          var o = other(p, n);
          if (o.depthL == null) { o.depthL = n.depthL + 1; queue.push(o); }
        });
      }
      nodes.forEach(function(n) {
        if (!n.depthL) return;
        var best = null;
        n.adj.forEach(function(p) {
          var o = other(p, n);
          if (o.depthL !== n.depthL - 1 || (o.type === 2 && o !== root)) return;
          if (!best || (p.parent - best.parent) > 0 || (p.parent === best.parent && p.lqi > best.lqi)) best = p;
        });
        if (best) { n.up = best; other(best, n).kids.push(n); }
      });
      nodes.forEach(function(n) { n.kids.sort(function(x, y) { return x.short - y.short; }); });
    }
    function leaves(n) { return n.kids.length ? n.kids.reduce(function(s, k) { return s + leaves(k); }, 0) : 1; }
    // Anneaux : un par saut, plus serres quand le reseau est profond
    var maxDepth = 0;
    nodes.forEach(function(n) { if (n.depthL > maxDepth) maxDepth = n.depthL; });
    var ring = maxDepth ? Math.max(95, Math.min(160, 300 / maxDepth)) : 95;
    function place(n, a0, a1) {
      var a = (a0 + a1) / 2, r = n.depthL * ring;
      n.x = r * Math.cos(a); n.y = r * Math.sin(a) * 0.75;
      var t = leaves(n), c = a0;
      n.kids.forEach(function(k) { var span = (a1 - a0) * leaves(k) / t; place(k, c, c + span); c += span; });
    }
    nodes.forEach(function(n) { n.x = null; n.y = null; });
    if (root) place(root, -Math.PI, Math.PI);
    // Appareils absents des tables de voisinage : en bas, a part
    var lost = nodes.filter(function(n) { return n.x == null; });
    var minX = -60, maxX = 60, minY = -40, maxY = 40;
    nodes.forEach(function(n) {
      if (n.x == null) return;
      minX = Math.min(minX, n.x); maxX = Math.max(maxX, n.x); minY = Math.min(minY, n.y); maxY = Math.max(maxY, n.y);
    });
    var lostY = maxY + 70;
    lost.forEach(function(n, i) {
      n.x = minX + (i % 6) * 110; n.y = lostY + 30 + Math.floor(i / 6) * 60;
      maxX = Math.max(maxX, n.x); maxY = Math.max(maxY, n.y);
    });

    // Appareil mis en avant : ses voisins restent nets, le reste s'estompe
    var near = {};
    if (focus != null && byAddr[focus]) {
      near[focus] = true;
      byAddr[focus].adj.forEach(function(p) { near[other(p, byAddr[focus]).short] = true; });
    } else {
      focus = null;
    }

    var vx = minX - 70, vy = minY - 30, vw = maxX - minX + 140, vh = maxY - minY + 60;
    var svg = '<svg viewBox="' + vx.toFixed(0) + ' ' + vy.toFixed(0) + ' ' + vw.toFixed(0) + ' ' + vh.toFixed(0) +
      '" style="width:100%;max-width:' + Math.round(vw * 1.4) + 'px;height:auto;font-size:11px">';
    var labels = '';
    Object.keys(pairs).forEach(function(k) {
      var p = pairs[k], A1 = byAddr[p.a], B1 = byAddr[p.b];
      var tree = (A1.up === p || B1.up === p);
      var mine = focus != null && (p.a === focus || p.b === focus);
      if (!tree && !mine && !showAll) return;
      var dim = focus != null && !mine;
      var title = (A1.name || hex4(A1.short)) + ' ↔ ' + (B1.name || hex4(B1.short)) + ' : LQI ' +
        (p.q[p.a] != null ? p.q[p.a] : '?') + ' / ' + (p.q[p.b] != null ? p.q[p.b] : '?');
      svg += '<line x1="' + A1.x.toFixed(1) + '" y1="' + A1.y.toFixed(1) + '" x2="' + B1.x.toFixed(1) + '" y2="' + B1.y.toFixed(1) +
        '" stroke="' + lqiColor(p.lqi) + '" stroke-width="' + (tree || mine ? 2.5 : 1) + '"' +
        (tree || mine ? '' : ' stroke-dasharray="4 3"') + ' opacity="' + (dim ? 0.15 : (tree || mine ? 1 : 0.6)) + '">' +
        '<title>' + esc(title) + '</title></line>';
      if (mine) {
        labels += '<text x="' + ((A1.x + B1.x) / 2).toFixed(1) + '" y="' + ((A1.y + B1.y) / 2 - 3).toFixed(1) +
          '" text-anchor="middle" font-weight="bold" fill="' + lqiColor(p.lqi) + '" stroke="var(--bs-body-bg, #fff)" stroke-width="3" paint-order="stroke">' +
          p.lqi + '</text>';
      }
    });
    svg += labels;
    if (lost.length) {
      svg += '<text x="' + (minX - 60).toFixed(0) + '" y="' + lostY.toFixed(0) + '" fill="currentColor" opacity="0.7">' +
        'Absents des tables de voisinage (aucun routeur ne les déclare) :</text>';
    }
    // Appareil : son icone (modele, puis DeviceId, comme les cartes) sur un
    // disque blanc ; pastille du type (C coordinateur, R routeur, T terminal)
    var BADGE = [['C', '#0d6efd'], ['R', '#198754'], ['T', '#6c757d'], ['?', '#adb5bd']];
    // Coordinateur sans reponse (#163) : certaines ZiGate ne renvoient pas leur
    // propre table. Rien ne manque (la carte vient des tables des routeurs) : gris,
    // pas rouge. Seul un routeur muet est signale en rouge.
    function noAnswer(n) { return n.status === 2 && n.type !== 0; }
    var coordMute = nodes.some(function(n) { return n.type === 0 && n.status === 2; });
    nodes.forEach(function(n) {
      var x = n.x.toFixed(1), y = n.y.toFixed(1), R = 17;
      var stroke = n.short === focus ? '#0d6efd' : (noAnswer(n) ? '#dc3545' : '#adb5bd');
      var label = n.type === 0 ? 'ZiGate' : (n.name || hex4(n.short));
      if (label.length > 16) label = label.slice(0, 15) + '…';
      var inner;
      if (n.type === 0) {
        inner = '<image href="img/logo.png" x="' + (n.x - 13).toFixed(1) + '" y="' + (n.y - 13).toFixed(1) + '" width="26" height="26" preserveAspectRatio="xMidYMid meet"/>';
      } else if (n.known) {
        var a = 'img/icon_' + encodeURIComponent(n.model || '-') + '.png';
        var b = 'img/icon_' + (Number(n.deviceId) || 0) + '.png';
        inner = '<image href="' + esc(a) + '" data-alt="' + esc(b) + '" data-ini="' + esc(n.name || n.model || '?') +
          '" onerror="window._zbSvgImgErr(this)" x="' + (n.x - 13).toFixed(1) +
          '" y="' + (n.y - 13).toFixed(1) + '" width="26" height="26" preserveAspectRatio="xMidYMid meet"/>';
      } else {
        inner = '<text x="' + x + '" y="' + (n.y + 5).toFixed(1) + '" text-anchor="middle" font-size="15" font-weight="bold" fill="#6c757d">?</text>';
      }
      var bd = BADGE[n.type] || BADGE[3];
      var dim = focus != null && !near[n.short];
      svg += '<g data-sa="' + n.short + '" style="cursor:pointer" opacity="' + (dim ? 0.3 : 1) + '"><title>' +
          esc((n.type === 0 ? 'ZiGate' : (n.name || n.ieee || '')) + ' ' + hex4(n.short) + ' – ' + NET_TYPE[n.type] +
          (n.status === 2 ? (n.type === 0 ? ' – table non fournie par la clé' : ' – sans réponse') : '') +
          ' (cliquer : ses liens)') + '</title>' +
        '<circle cx="' + x + '" cy="' + y + '" r="' + R + '" fill="#fff" stroke="' + stroke +
          '" stroke-width="' + (noAnswer(n) || n.short === focus ? 3 : 1.5) + '"/>' + inner +
        '<circle cx="' + (n.x + 13).toFixed(1) + '" cy="' + (n.y - 13).toFixed(1) + '" r="7" fill="' + bd[1] + '" stroke="#fff" stroke-width="1.5"/>' +
        '<text x="' + (n.x + 13).toFixed(1) + '" y="' + (n.y - 10).toFixed(1) + '" text-anchor="middle" font-size="9" font-weight="bold" fill="#fff">' + bd[0] + '</text>' +
        '<text x="' + x + '" y="' + (n.y + R + 12).toFixed(1) + '" text-anchor="middle" fill="currentColor"' +
          ' stroke="var(--bs-body-bg, #fff)" stroke-width="3" stroke-linejoin="round" paint-order="stroke">' + esc(label) + '</text></g>';
    });
    svg += '</svg>' +
      '<div class="small text-muted">Pastille : <b style="color:#0d6efd">C</b> coordinateur, <b style="color:#198754">R</b> routeur, ' +
      '<b style="color:var(--bs-secondary-color)">T</b> terminal (end device). ' +
      'Lien plein : rattachement de chaque appareil à son meilleur voisin plus proche du coordinateur ; pointillé : autre voisin. ' +
      'Couleur : <span style="color:#198754">LQI ≥ 150</span>, <span style="color:#fd7e14">80 à 149</span>, <span style="color:#dc3545">&lt; 80</span>. ' +
      'Contour rouge : routeur qui n\'a pas répondu. Cliquer sur un appareil affiche tous ses liens.' +
      (coordMute ? ' La ZiGate n\'a pas renvoyé sa propre table de voisinage : la carte est construite avec les tables ' +
        'des routeurs.' : '') + '</div>';
    $('#zn-graph').html(svg);

    var STATUS = ['à interroger', 'table lue', 'sans réponse', 'non interrogé'];
    var rows = nodes.slice().sort(function(x, y) {
      return (x.depthL == null) - (y.depthL == null) || (x.depthL || 0) - (y.depthL || 0) || x.short - y.short;
    }).map(function(n) {
      var nb = n.adj.slice().sort(function(x, y) { return y.lqi - x.lqi; }).map(function(p) {
        var o = other(p, n);
        return '<span class="text-nowrap">' + esc(o.type === 0 ? 'ZiGate' : (o.name || hex4(o.short))) +
          ' <span style="color:' + lqiColor(p.lqi) + '">' + p.lqi + '</span></span>';
      });
      var parent = n.up ? other(n.up, n) : null;
      var seenTxt = n.ago != null && n.ago >= 0 ? 'il y a ' + fmtAgo(n.ago) + (n.lqi ? ' (LQI ' + n.lqi + ')' : '') : '-';
      return '<tr data-sa="' + n.short + '" style="cursor:pointer" class="' + (n.short === focus ? 'table-primary' : (noAnswer(n) ? 'table-danger' : '')) + '">' +
        '<td>' + (n.type === 0 ? 'Coordinateur (ZiGate)' : n.known ? esc(n.name || '-') : '<small class="text-muted">Inconnu de la box</small><br><small>' + esc(n.ieee || '-') + '</small>') + '</td>' +
        '<td>' + hex4(n.short) + '</td><td>' + NET_TYPE[n.type] + '</td><td>' + (n.depthL != null ? n.depthL : '-') + '</td>' +
        '<td>' + (parent ? esc(parent.type === 0 ? 'ZiGate' : (parent.name || hex4(parent.short))) : '-') + '</td>' +
        '<td>' + (n.type === 0 && n.status === 2 ? 'non fournie par la clé' : STATUS[n.status]) +
          (n.status === 1 ? ' (' + n.entries + ')' : '') + '</td>' +
        '<td class="small">' + seenTxt + '</td>' +
        '<td class="small">' + (nb.join(', ') || '-') + '</td></tr>';
    });
    $('#zn-table').html('<div class="table-responsive"><table class="table table-sm align-middle">' +
      '<thead><tr><th>Appareil</th><th>Adresse</th><th>Type</th><th>Sauts</th><th>Rattaché à</th><th>Table</th>' +
      '<th>Dernière trame</th><th>Voisins (LQI)</th></tr></thead><tbody>' +
      rows.join('') + '</tbody></table></div>');
  }

  // Console des trames ZiGate (/logs + /getLogBuffer de la LiXee-Box) :
  // lignes nouvelles toutes les 2 s, pause et effacement
  function consoleTab() {
    zbHead('Console ZiGate');
    $('#zb-tab').html(
      '<div class="d-flex flex-wrap gap-2 mb-2 align-items-center">' +
        '<button class="btn btn-sm btn-outline-primary" id="zc-pause">Pause</button>' +
        '<button class="btn btn-sm btn-outline-danger zc-cmd" data-cmd="ClearConsole">Effacer</button>' +
      '</div>' +
      '<pre id="zc-log" style="height:60vh;overflow:auto;background:#1e1e1e;color:#d4d4d4;font-size:12px;padding:10px;border-radius:6px;"></pre>');
    var last = 0, paused = false;
    function load() {
      if (paused || !$('#zc-log').length) return;
      $.getJSON('/api/zigbee/console', { since: last, max: 200 }).done(function(d) {
        var $l = $('#zc-log'), el = $l[0];
        var atEnd = el.scrollTop + el.clientHeight >= el.scrollHeight - 20;
        (d.lines || []).forEach(function(t) { $l.append(document.createTextNode(t + '\n')); });
        // Garder les 2000 dernieres lignes
        var txt = $l.text().split('\n');
        if (txt.length > 2000) $l.text(txt.slice(-2000).join('\n'));
        if (atEnd) el.scrollTop = el.scrollHeight;
        if (d.last != null) last = d.last;
      });
    }
    $('#zc-pause').on('click', function() {
      paused = !paused;
      $(this).text(paused ? 'Reprendre' : 'Pause');
      if (!paused) load();
    });
    $('.zc-cmd').on('click', function() {
      var c = $(this).data('cmd');
      post('/api/zigbee/cmd', { cmd: c }).then(function() {
        if (c === 'ClearConsole') { $('#zc-log').empty(); last = 0; }
        load();
      }, function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); });
    });
    load();
    A.pageInterval(load, 2000);
  }

  // Boutons d'ajout selon les modules detectes (Zigbee et/ou LoRa). Tant que
  // /api/system/info n'a pas repondu, seul le bouton Zigbee est propose.
  function addDeviceButtons() {
    var m = A.modules() || {};
    var known = ('zigbee' in m) || ('lora' in m);
    var h = '';
    if (!known || m.zigbee) h += '<a class="btn btn-primary m-1" href="#assistDevice">Ajouter un appareil' + (m.lora ? ' Zigbee' : '') + '</a>';
    if (m.lora) h += '<a class="btn btn-primary m-1" href="#assistLora">Ajouter un appareil' + (m.zigbee ? ' LoRa' : '') + '</a>';
    return h;
  }

  function devicesTab() {
    zbHead('Config appareils Zigbee',
      '<a class="btn btn-primary d-inline-flex align-items-center gap-1 ui-btn-ico" href="#assistDevice">' + ICO.plus + 'Ajouter</a>');
    $('#zb-tab').html(
      '<div class="row g-4" id="zb-cfg-list" style="font-size:12px;"><div class="col-12 text-center"><div class="spinner-border"></div></div></div>');
    var ha = false;

    function row(k, v) {
      return '<tr><td class="zbc-k">' + esc(k) + '</td><td class="zbc-v">' + v + '</td></tr>';
    }

    function load() {
      $.when($.getJSON('/api/zigbee/devices'), $.getJSON('/api/zigbee/cards')).done(function(a, b) {
        var devs = a[0] || [];
        ha = !!(b[0] && b[0].ha);
        if (!devs.length) {
          $('#zb-cfg-list').html('<p class="col-12 text-muted">Aucun appareil pour l\'instant.</p>');
          return;
        }
        var h = '';
        devs.forEach(function(d) {
          var fiche = '#device?ieee=' + esc(d.ieee);
          h += '<div class="col-12 col-sm-6 col-md-4 col-lg-3 zbc-cont"><div class="zbc-card">' +
            '<div class="zbc-head"><a href="' + fiche + '">' + devIcon(d) + esc(d.alias || d.model || d.ieee) + '</a>' +
              '<span class="zb-radio">' + radioIcon(d.radio, d) + '</span></div>' +
            '<div class="zbc-body"><table style="width:100%;font-size:12px;">' +
              row('IEEE', esc(d.ieee)) +
              row('Fabricant', esc(d.manufacturer || '')) +
              row('Mod\u00e8le', esc(d.model || '')) +
              row('Adresse courte', hex4(d.short)) +
              row('Device Id', hex4(d.deviceId) + ' <a class="zb-c" data-op="rediscover" data-ieee="' + esc(d.ieee) + '" title="Redécouvrir (endpoints, Device ID)">' + ICO.refresh + '</a>') +
              row('Version', esc(d.swVersion || '') + ' <a class="zb-c" data-op="refresh" data-ieee="' + esc(d.ieee) + '" title="Relire la version">' + ICO.refresh + '</a>') +
              row('Vu le', esc(fmtSeen(d))) +
              row('LQI', hex2(d.lqi)) +
            '</table>' +
            '<div class="zb-ota" data-ieee="' + esc(d.ieee) + '" style="display:none;margin-top:10px;"></div>' +
            '<div style="flex:1 0 1rem"></div><div class="zbc-btns">' +
              '<a href="' + fiche + '" class="btn btn-outline-info" title="Fiche appareil">' + ICO.card + '</a>' +
              '<a href="#zigbeeOta?ieee=' + esc(d.ieee) + '" class="btn btn-outline-warning" title="Mise &agrave; jour du firmware (OTA)">' + ICO.ota + '</a>' +
              (ha ? '<button class="btn btn-outline-warning zb-c" data-op="discover" data-ieee="' + esc(d.ieee) + '" title="D\u00e9couverte MQTT">' + ICO.mqtt + '</button>' : '') +
              '<button class="btn btn-outline-warning zb-c" data-op="refresh" data-ieee="' + esc(d.ieee) + '" title="Actualiser">' + ICO.refresh + '</button>' +
              '<button class="btn btn-outline-danger zb-c" data-op="delete" data-ieee="' + esc(d.ieee) + '" title="Supprimer">' + ICO.trash + '</button>' +
            '</div></div></div></div>';
        });
        $('#zb-cfg-list').html(h);
        otaBars();
      }).fail(function() { $('#zb-cfg-list').html('<div class="col-12"><div class="alert alert-danger">Erreur de chargement.</div></div>'); });
    }

    // Avancement d'une mise a jour OTA sur la fiche concernee (OTAUpdateBar de la Box)
    function otaBars() {
      if (!$('.zb-ota').length) return;
      $.getJSON('/api/zigbee/ota/status', function(d) {
        $('.zb-ota').hide();
        if (!d.ieee) return;
        var el = $('.zb-ota[data-ieee="' + d.ieee + '"]');
        var running = d.state === 'notified' || d.state === 'transfer';
        var show = running || ((d.state === 'done' || d.state === 'error') && d.since >= 0 && d.since < 600);
        if (!el.length || !show) return;
        el.html(otaHtml(d)).show();
      });
    }
    A.pageInterval(otaBars, 5000);

    $('#zb-tab').off('.zbcfg').on('click.zbcfg', '.zb-c', function() {
      var op = $(this).data('op'), ieee = $(this).attr('data-ieee');
      if (op === 'delete') {
        confirmPost('Supprimer l\'appareil ' + ieee + ' ? Il quittera le réseau Zigbee et ses données seront effacées.',
          '/api/zigbee/delete', { ieee: ieee }, load);
      } else if (op === 'rediscover') {
        confirmPost('Relire les endpoints et le Device ID de ' + ieee + ' ? La configuration (template, bind, reporting) sera ensuite relancée.\n\n' +
          'Appareil sur pile : réveillez-le (appui sur son bouton) juste avant.',
          '/api/zigbee/rediscover', { ieee: ieee }, function() { setTimeout(load, 3000); setTimeout(load, 8000); });
      } else {
        confirmPost(null, '/api/zigbee/' + op, { ieee: ieee }, op === 'refresh' ? function() { setTimeout(load, 2500); } : null);
      }
    });
    load();
  }

  // Telecommande infrarouge (Zosung) : apprentissage, codes nommes, emission.
  // Le numero d'un code (#) sert aux actions des regles (commande 201).
  function irPanel(ieee) {
    var $p = $('#zb-ir');
    $p.html(
      '<div class="d-flex flex-wrap gap-2 align-items-center mb-2">' +
        '<button class="btn btn-sm btn-primary" id="ir-learn">Apprendre un code</button>' +
        '<button class="btn btn-sm btn-outline-secondary" id="ir-stop">Arr\u00eater</button>' +
        '<span class="small text-muted" id="ir-state"></span></div>' +
      '<div id="ir-learned" class="mb-3" style="display:none;">' +
        '<label class="form-label small mb-0">Dernier code appris</label>' +
        '<textarea class="form-control form-control-sm font-monospace" id="ir-code" rows="2" readonly></textarea>' +
        '<div class="d-flex flex-wrap gap-2 mt-2"><input class="form-control form-control-sm" id="ir-name" maxlength="31" placeholder="Nom (ex. Clim ON)" style="max-width:220px;">' +
        '<button class="btn btn-sm btn-primary" id="ir-save">Enregistrer</button>' +
        '<button class="btn btn-sm btn-outline-primary" id="ir-test">Tester</button></div></div>' +
      '<div id="ir-list"></div>' +
      '<details class="mt-2"><summary class="small">Envoyer un code (base64)</summary>' +
        '<div class="d-flex gap-2 mt-2"><input class="form-control form-control-sm font-monospace" id="ir-raw">' +
        '<button class="btn btn-sm btn-primary" id="ir-raw-send">Envoyer</button></div></details>');

    function op(o, msg) {
      o.ieee = ieee;
      return post('/api/zigbee/ir', o).then(function(r) {
        A.showAlert(esc(okMsg(r, msg || 'OK')));
        load();
        if (o.op === 'save' || o.op === 'delete') refreshActions();
      }, function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); });
    }
    // Chaque code enregistre est une action de l'appareil : barre d'actions relue
    function refreshActions() {
      $.getJSON('/api/zigbee/device?ieee=' + encodeURIComponent(ieee)).done(function(d) {
        $('#zb-actions').html(actionsHtml(d));
        $('#zb-actions-h').toggle((d.actions || []).length > 0);
      });
    }
    var lastCode = '';
    function load() {
      if (!$('#zb-ir').length) return;
      $.getJSON('/api/zigbee/ir', { ieee: ieee }).done(function(st) {
        $('#ir-state').text(st.learning ? 'En apprentissage : visez le r\u00e9cepteur et appuyez sur la touche\u2026' :
                            (st.sending ? 'Emission en cours\u2026' : (st.lastSend === 'ok' ? 'Dernier code \u00e9mis' : '')));
        if (st.learned && st.learned !== lastCode) {
          lastCode = st.learned;
          $('#ir-code').val(st.learned);
          $('#ir-learned').show();
        }
        var h = '';
        (st.codes || []).forEach(function(c) {
          h += '<div class="d-flex align-items-center gap-2 mb-1"><span class="badge bg-secondary">#' + c.i + '</span>' +
               '<span style="flex:1;">' + esc(c.name) + '</span>' +
               '<button class="btn btn-sm btn-primary ir-send" data-i="' + c.i + '">Envoyer</button>' +
               '<button class="btn btn-sm btn-outline-danger ir-del" data-i="' + c.i + '">&times;</button></div>';
        });
        $('#ir-list').html(h ? '<label class="form-label small mb-1">Codes enregistr\u00e9s (aussi en actions de l\'appareil : fiche, r\u00e8gles, groupes, Home Assistant)</label>' + h : '<div class="small text-muted">Aucun code enregistr\u00e9.</div>');
      });
    }
    $p.on('click', '#ir-learn', function() { op({ op: 'learn' }); });
    $p.on('click', '#ir-stop', function() { op({ op: 'stop' }); });
    $p.on('click', '#ir-save', function() {
      var n = $.trim($('#ir-name').val());
      if (!n) { A.showAlert('Donnez un nom au code', 'warning'); return; }
      op({ op: 'save', name: n, code: $('#ir-code').val() });
    });
    $p.on('click', '#ir-test', function() { op({ op: 'send', code: $('#ir-code').val() }); });
    $p.on('click', '#ir-raw-send', function() { op({ op: 'send', code: $.trim($('#ir-raw').val()) }); });
    $p.on('click', '.ir-send', function() { op({ op: 'send', index: Number($(this).data('i')) }); });
    $p.on('click', '.ir-del', function() {
      if (!window.confirm('Supprimer ce code ?')) return;
      op({ op: 'delete', index: Number($(this).data('i')) });
    });
    load();
    A.pageInterval(load, 3000);
  }

  // Etat d'une mise a jour OTA Zigbee (carte de la liste et page OTA)
  function otaHtml(d) {
    if (d.state === 'notified') {
      return '<div class="text-center">Image annonc&eacute;e, en attente de l\'appareil&hellip;</div>' +
        '<div class="progress"><div class="progress-bar progress-bar-striped progress-bar-animated" style="width:100%"></div></div>' +
        '<div class="text-center text-muted small">Un appareil sur pile se r&eacute;veille parfois apr&egrave;s plusieurs minutes : appuyez sur son bouton.</div>';
    }
    if (d.state === 'transfer') {
      return '<div class="text-center">En cours : ' + d.pct + ' %</div>' +
        '<div class="progress"><div class="progress-bar" style="width:' + d.pct + '%"></div></div>' +
        '<div class="text-center text-muted small">' + d.offset + ' / ' + d.total + ' octets</div>';
    }
    if (d.state === 'done') {
      return '<div class="text-center" style="color:#27ae60;font-weight:500;">Mise &agrave; jour termin&eacute;e, l\'appareil red&eacute;marre.</div>';
    }
    if (d.state === 'error') {
      return '<div class="text-center" style="color:#c0392b;font-weight:500;">&Eacute;chec : ' + esc(d.msg) + '</div>';
    }
    return '';
  }

  // ==========================================================================
  // PAGE : mise a jour du firmware d'un appareil Zigbee (/ota?id= de la Box)
  // ==========================================================================
  var OTA_CHUNK = 16384;

  function pageZigbeeOta() {
    var ieee = String(A.params().ieee || A.params().id || '');
    A.setContent('<div class="container py-4" id="zb-ota-page"><div class="spinner-border"></div></div>');
    $.getJSON('/api/zigbee/device?ieee=' + encodeURIComponent(ieee)).done(function(d) {
      render(d);
    }).fail(function(xhr) {
      $('#zb-ota-page').html('<div class="alert alert-danger">' + esc(errMsg(xhr, 'Appareil introuvable')) + '</div>' +
        '<a class="btn btn-primary" href="#configDevices">Retour</a>');
    });

    function render(d) {
      $('#zb-ota-page').html(
        '<h4>Mise &agrave; jour du firmware &mdash; ' + esc(devName(d)) + '</h4>' +
        '<p style="color:var(--bs-secondary-color);font-family:Courier New,monospace;">' + esc(d.ieee) + ' &middot; ' + esc(d.model || '') + '</p>' +
        '<div class="alert alert-info">Choisissez le fichier OTA Zigbee du fabricant (<b>.ota</b>, <b>.zigbee</b> ou <b>.bin</b> ' +
          'commen&ccedil;ant par l\'en-t&ecirc;te 0x0BEEF11E). Le pont l\'annonce &agrave; l\'appareil, qui le t&eacute;l&eacute;charge ' +
          'ensuite bloc par bloc : comptez de 10 minutes &agrave; plus d\'une heure. Un appareil sur pile doit &ecirc;tre r&eacute;veill&eacute;.</div>' +
        '<div class="mb-3"><label class="form-label">Fichier OTA</label>' +
          '<input class="form-control" type="file" id="zb-ota-file" accept=".ota,.zigbee,.bin"></div>' +
        '<button class="btn btn-warning" id="zb-ota-go">Lancer la mise &agrave; jour</button> ' +
        '<button class="btn btn-outline-primary" id="zb-ota-again" style="display:none;">Relancer avec le fichier d&eacute;j&agrave; d&eacute;pos&eacute;</button> ' +
        '<button class="btn btn-secondary" id="zb-ota-cancel" style="display:none;">Annuler</button> ' +
        '<a class="btn btn-link" href="#configDevices">Retour</a>' +
        '<div style="margin-top:20px;"><div id="zb-ota-msg" style="font-weight:500;"></div>' +
          '<div class="progress mt-2" style="height:8px;"><div id="zb-ota-up" class="progress-bar bg-secondary" style="width:0%;"></div></div>' +
          '<div id="zb-ota-state" class="mt-3"></div></div>');

      function setMsg(t, color) { $('#zb-ota-msg').html(t).css('color', color || ''); }
      function post(url, data, raw) {
        var opt = { url: url, method: 'POST' };
        if (raw) { opt.data = data; opt.processData = false; opt.contentType = 'application/octet-stream'; }
        else { opt.data = JSON.stringify(data); opt.contentType = 'application/json'; }
        return $.ajax(opt);
      }
      function upload(file) {
        var n = Math.ceil(file.size / OTA_CHUNK), i = 0;
        setMsg('Envoi du fichier au pont&hellip;');
        return post('/api/lora/ota/init?id=' + encodeURIComponent(d.ieee), { totalSize: file.size }).then(function next() {
          if (i >= n) return post('/api/lora/ota/finish', {});
          var part = file.slice(i * OTA_CHUNK, Math.min((i + 1) * OTA_CHUNK, file.size));
          return post('/api/lora/ota/chunk?n=' + i, part, true).then(function() {
            i++;
            $('#zb-ota-up').css('width', Math.round(100 * i / n) + '%');
            return next();
          });
        });
      }

      $('#zb-ota-go').on('click', function() {
        var file = $('#zb-ota-file')[0].files[0];
        if (!file) { setMsg('Choisissez un fichier.', '#c0392b'); return; }
        if (file.size > 1048576) { setMsg('Fichier trop volumineux (1 Mo maximum).', '#c0392b'); return; }
        $('#zb-ota-go').prop('disabled', true);
        upload(file).then(function(r) {
          setMsg(esc((r && r.message) || 'Image annonc\u00e9e'), '#27ae60');
          poll();
        }, function(xhr) {
          setMsg('Erreur : ' + esc(errMsg(xhr, 'd\u00e9p\u00f4t refus\u00e9')), '#c0392b');
          $('#zb-ota-go').prop('disabled', false);
        });
      });
      $('#zb-ota-again').on('click', function() {
        A.postJSON('/api/zigbee/ota/start', { ieee: d.ieee }).then(function(r) {
          setMsg(esc((r && r.message) || 'Image annonc\u00e9e'), '#27ae60');
          poll();
        }, function(xhr) { setMsg('Erreur : ' + esc(errMsg(xhr, 'refus')), '#c0392b'); });
      });
      $('#zb-ota-cancel').on('click', function() {
        if (!window.confirm('Abandonner la mise \u00e0 jour ?')) return;
        A.postJSON('/api/zigbee/ota/cancel', {}).then(poll);
      });

      function poll() {
        if (!$('#zb-ota-page').length) return;
        $.getJSON('/api/zigbee/ota/status?ieee=' + encodeURIComponent(d.ieee), function(st) {
          var mine = st.ieee === d.ieee;
          var running = mine && (st.state === 'notified' || st.state === 'transfer');
          $('#zb-ota-state').html(mine ? otaHtml(st) : '');
          $('#zb-ota-cancel').toggle(running);
          $('#zb-ota-again').toggle(!running && !!st.file);
          $('#zb-ota-go').prop('disabled', running);
        });
      }
      poll();
      A.pageInterval(poll, 4000);
    }
  }

  function coordinatorTab() {
    // Libelles et bulles d'aide explicites (issue #86)
    zbHead('Config Zigbee',
      '<button type="button" class="btn btn-sm btn-outline-secondary zb-cmd" data-cmd="Network" ' +
        'title="Relit l\'état du réseau Zigbee auprès de la ZiGate (adresse, PAN, canal). Ne modifie rien.">Lire l\'état du réseau</button>');
    $('#zb-tab').html(
      '<div class="card shadow-sm"><div class="card-body">' +
      A.uiSection('Coordinateur',
        '<div id="zb-coord"><div class="spinner-border spinner-border-sm"></div></div>' +
        '<div class="mb-2"><button type="button" class="btn btn-sm btn-outline-secondary zb-cmd" data-cmd="Reset" ' +
          'title="Redémarre seulement la puce radio Zigbee (ZiGate), pas la box. Le réseau Zigbee et les appareils sont conservés.">Redémarrer la ZiGate (module radio Zigbee)</button></div>') +
      A.uiSection('Voyant de la ZiGate',
        '<div class="d-flex flex-wrap align-items-center gap-2 mb-2">' +
          '<button type="button" class="btn btn-sm btn-outline-secondary zb-cmd" data-cmd="SetLed" data-value="1">Allumer</button>' +
          '<button type="button" class="btn btn-sm btn-outline-secondary zb-cmd" data-cmd="SetLed" data-value="0">Éteindre</button>' +
        '</div>') +
      A.uiSection('Canaux Zigbee',
        '<label class="form-label mb-1" for="zb-chan">Masque de canaux</label>' +
        '<div class="input-group mb-2" style="max-width:24rem;">' +
          '<input class="form-control" id="zb-chan" type="text" placeholder="ex. 15 ou 0x07FFF800">' +
          '<button type="button" class="btn btn-primary" id="zb-chan-set">Appliquer</button>' +
        '</div>' +
        '<div class="form-text mt-0 mb-2">Un canal (11 à 26) ou un masque en hexa. La ZiGate redémarre.</div>') +
      // Mise a jour de la ZiGate : LiXee-Box Pro seulement (l'ESP programme le
      // JN5189), section affichee si /api/zigbee/firmware/status le permet
      '<div id="zfw-card" style="display:none">' +
      A.uiSection('Mise à jour de la ZiGate',
        '<div id="zfw-version" class="small mb-2"></div>' +
        '<p class="small text-muted">Image <code>.bin</code> du JN5189 (ZiGate). Le module est programmé puis vérifié ' +
          'depuis la box (environ 1 min) ; la box redémarre ensuite. Seule la zone du firmware est effacée : ' +
          'le réseau Zigbee (PDM) est conservé.</p>' +
        '<input type="file" class="form-control mb-2" id="zfw-file" accept=".bin">' +
        '<button type="button" class="btn btn-primary mb-2" id="zfw-btn">Mettre à jour la ZiGate</button>' +
        '<div id="zfw-p" class="mb-2" style="display:none">' +
          '<div class="progress" style="height:20px"><div class="progress-bar" role="progressbar" style="width:0%">0%</div></div>' +
          '<div class="small mt-1 zfw-msg"></div>' +
        '</div>') +
      '</div>' +
      // Complement du pont : nettoyage de la table (l'appairage a sa propre page)
      A.uiSection('Table de la ZiGate',
        '<div class="mb-2"><button class="btn btn-sm btn-outline-secondary zb-cmd" data-cmd="CleanGhosts" ' +
          'title="Cherche dans la table de la ZiGate les appareils qu\'elle connaît encore mais que la box ne connaît plus (appareils supprimés, fantômes), les retire de la table restaurée et relance le réseau Zigbee." ' +
          'data-confirm="Chercher les fantômes dans la table de la ZiGate et relancer son réseau ?">Nettoyer la table de la ZiGate</button> ' +
        '<span id="zb-ghost" class="small text-muted"></span></div>') +
      // Outil de lecture d'attribut a la demande
      A.uiSection('Lecture d\'attribut à la demande',
        '<div class="text-muted small mb-2">Envoie une requête <i>Read Attributes</i> vers l\'appareil et affiche la valeur reçue. ' +
        'Cluster et attribut en <b>hexa</b> (ex. FF66 / 0217 = STGE).</div>' +
        '<div class="d-flex flex-wrap gap-2 align-items-end mb-2">' +
          '<div><label class="small text-muted">Appareil</label><select id="zb-rd-dev" class="form-select" style="width:240px;"></select></div>' +
          '<div><label class="small text-muted">Cluster (hex)</label><input id="zb-rd-cl" class="form-control" style="width:110px;" placeholder="FF66"></div>' +
          '<div><label class="small text-muted">Attribut (hex)</label><input id="zb-rd-at" class="form-control" style="width:110px;" placeholder="0217"></div>' +
          '<button class="btn btn-primary" id="zb-rd-go">Lire</button>' +
        '</div><div id="zb-rd-res" class="mb-2 p-2 rounded" style="display:none;"></div>') +
      A.uiDangerZone(
        '<div class="d-flex flex-wrap align-items-center gap-2 mb-2">' +
          '<button type="button" class="btn btn-sm btn-outline-danger zb-cmd" data-cmd="ErasePDM" ' +
            'title="Efface la mémoire réseau de la ZiGate (PDM) : le réseau Zigbee est perdu et tous les appareils devront être réappairés." ' +
            'data-confirm="Effacer la PDM ? Tout le réseau Zigbee sera perdu et les appareils devront être réappairés.">Effacer le réseau Zigbee</button>' +
          '<span class="small text-muted">Tous les appareils devront être réappairés.</span>' +
        '</div>') +
      '</div></div>');

    function cmd(c, v, question) {
      var o = { cmd: c };
      if (v !== undefined && v !== '') o.value = v;
      confirmPost(question, '/api/zigbee/cmd', o, function() { setTimeout(loadCoord, 1500); });
    }

    function loadCoord() {
      $.getJSON('/api/zigbee/coordinator').done(function(c) {
        var ok = '<span class="badge bg-success">OK</span>', nok = '<span class="badge bg-danger">Non d\u00e9marr\u00e9</span>';
        var rows = [
          ['Adresse MAC', c.stateKnown ? esc(c.ieee) : '-'],
          ['Version', c.versionKnown ? esc(c.version) : '-'],
          ['R\u00e9seau', c.network ? ok : nok],
          ['Canal', c.channel || '-'],
          ['PAN ID', c.stateKnown ? esc(c.panId) : '-'],
          ['Voyant', c.led === 1 ? 'allumé' : (c.led === 0 ? 'éteint' : '-')]
        ];
        var h = '';
        h = '<table class="table table-sm table-borderless w-auto mb-2">';
        rows.forEach(function(r) { h += '<tr><td class="text-muted ps-0 pe-4">' + esc(r[0]) + '</td><td>' + r[1] + '</td></tr>'; });
        h += '</table>';
        $('#zb-coord').html(h);
        // Champ pre-rempli avec le canal en cours (une fois, sans ecraser une saisie)
        var $ch = $('#zb-chan');
        if (c.channel && !$ch.data('prefilled') && !$ch.val() && document.activeElement !== $ch[0]) {
          $ch.val(c.channel).data('prefilled', true);
        }
        // Sans reponse (0x8602) : la commande n'existe qu'a partir du firmware
        // ZiGate 3.24 (serie 03xx < 03A0 ; 3.A0 = autre serie, sans elle) (#163)
        var fw = /Ver:\s*([0-9a-f]{4})/i.exec(c.version || '');
        var fwv = fw ? parseInt(fw[1], 16) : -1;
        var noCmd = fwv >= 0 && (fwv < 0x0324 || fwv >= 0x03A0);
        $('#zb-ghost').text(c.ghostPending ? 'en cours...' :
          c.ghostResult === -2 ? (noCmd ?
            'non disponible : le firmware de la ZiGate (' + fw[1] + ') n\u2019a pas cette commande, il faut le firmware 3.24 ou plus r\u00e9cent' :
            'pas de r\u00e9ponse de la ZiGate, r\u00e9essayer') :
          (c.ghostResult >= 0 ? c.ghostResult + ' fant\u00f4me(s) trouv\u00e9(s), d\u00e9tail dans la console' : ''));
      }).fail(function() { $('#zb-coord').html('<div class="text-danger">Erreur de chargement.</div>'); });
    }

    $.getJSON('/api/zigbee/devices').done(function(devs) {
      var $s = $('#zb-rd-dev');
      (devs || []).forEach(function(d) { $s.append($('<option>').val(d.ieee).text(devName(d) + ' (' + hex4(d.short) + ')')); });
      if (!(devs || []).length) $s.append($('<option>').val('').text('Aucun appareil'));
    });

    var $t = $('#zb-tab');
    $t.add('#zb-head').off('.zbco');
    // Commandes du contenu et de l'en-tete (Lire l'etat du reseau)
    $t.add('#zb-head').on('click.zbco', '.zb-cmd', function() {
      cmd($(this).data('cmd'), $(this).attr('data-value'), $(this).attr('data-confirm'));
    });
    $t.on('click.zbco', '#zb-chan-set', function() {
      var v = $.trim($('#zb-chan').val());
      if (!v) return;
      cmd('SetChannelMask', v, 'Changer le canal ou le masque (' + v + ') ? La ZiGate va red\u00e9marrer.');
    });
    // Mise a jour de la ZiGate (LiXee-Box Pro)
    function zfwProgress(pct, msg, kind) {
      var $p = $('#zfw-p').show(), $bar = $p.find('.progress-bar');
      if (pct !== null && pct !== undefined) $bar.css('width', pct + '%').text(pct + '%');
      $bar.toggleClass('bg-danger', kind === 'error').toggleClass('bg-success', kind === 'done');
      $p.find('.zfw-msg').toggleClass('text-danger', kind === 'error').text(msg || '');
    }
    function zfwWaitReboot() {
      zfwProgress(100, 'Redémarrage de la box...', 'done');
      var tries = 0;
      setTimeout(function poll() {
        $.ajax({ url: '/api/system/info', dataType: 'json', timeout: 3000 })
          .done(function() { window.location.reload(); })
          .fail(function() {
            if (++tries < 40) setTimeout(poll, 3000);
            else zfwProgress(100, 'La box ne répond pas encore : rechargez la page.', 'error');
          });
      }, 8000);
    }
    function zfwPoll() {
      $('#zfw-btn').prop('disabled', true);
      var id = A.pageInterval(function() {
        $.ajax({ url: '/api/zigbee/firmware/status', dataType: 'json', timeout: 4000 }).done(function(s) {
          if (s.state === 'error') {
            clearInterval(id);
            zfwProgress(null, s.msg || 'Erreur', 'error');
            $('#zfw-btn').prop('disabled', false);
          } else if (s.state === 'done') {
            clearInterval(id);
            zfwWaitReboot();
          } else {
            zfwProgress(s.pct || 0, s.msg || 'En cours...');
          }
        });
      }, 1500);
    }
    $.getJSON('/api/zigbee/firmware/status').done(function(s) {
      if (!s || !s.available) return;
      $('#zfw-card').show();
      if (s.state === 'running') zfwPoll();
      $.getJSON('/api/zigbee/coordinator').done(function(c) {
        $('#zfw-version').text(c.versionKnown ? 'Version actuelle : ' + c.version : 'La ZiGate ne répond pas (firmware absent ?)');
      });
    });
    $t.on('click.zbco', '#zfw-btn', function() {
      var file = $('#zfw-file')[0].files[0];
      if (!file) { A.showAlert('Choisir un fichier .bin', 'warning'); return; }
      if (!confirm('Mettre à jour la ZiGate avec ' + file.name + ' ? La box redémarrera.')) return;
      var reader = new FileReader();
      reader.onload = function() {
        zfwProgress(0, 'Envoi du fichier...');
        $.ajax({
          url: '/api/zigbee/firmware',
          method: 'POST',
          contentType: 'application/octet-stream',
          processData: false,
          data: reader.result
        }).done(function() { zfwPoll(); })
          .fail(function(xhr) { zfwProgress(null, errMsg(xhr), 'error'); });
      };
      reader.readAsArrayBuffer(file);
    });
    $t.on('click.zbco', '#zb-rd-go', function() {
      var ieee = $('#zb-rd-dev').val();
      var cl = parseInt($('#zb-rd-cl').val(), 16), at = parseInt($('#zb-rd-at').val(), 16);
      var $r = $('#zb-rd-res').show();
      if (!ieee || isNaN(cl) || isNaN(at) || cl > 0xFFFF || at > 0xFFFF) { $r.css('background', '#fce8e6').text('Appareil, cluster ou attribut invalide'); return; }
      $r.css('background', '#e8f0fe').text('Lecture envoy\u00e9e, attente de la r\u00e9ponse\u2026');
      var sent = Date.now();
      post('/api/zigbee/read', { ieee: ieee, cluster: cl, attr: at }).done(function() { poll(0); })
        .fail(function(xhr) { $r.css('background', '#fce8e6').text('\u2717 ' + errMsg(xhr, '\u00c9chec de l\'envoi')); });
      function poll(n) {
        if (n > 6) { $r.css('background', '#fff3cd').text('\u26a0 Pas de r\u00e9ponse (l\'appareil dort peut-\u00eatre, ou attribut non support\u00e9).'); return; }
        setTimeout(function() {
          $.getJSON('/api/zigbee/read_value?ieee=' + ieee + '&cluster=' + cl + '&attr=' + at).done(function(v) {
            // Valeur fraiche : recue depuis la demande (age inferieur au temps ecoule)
            if (v.value && v.age != null && v.age <= Math.ceil((Date.now() - sent) / 1000) + 1) {
              var extra = (v.text && v.text !== v.value) ? ' (= ' + v.text + ')' : '';
              $r.css('background', '#e6f4ea').html('&#10003; Valeur : <b>' + esc(v.value) + '</b>' + esc(extra));
            } else poll(n + 1);
          }).fail(function() { poll(n + 1); });
        }, 1200);
      }
    });

    loadCoord();
    A.pageInterval(loadCoord, 3000);
  }

  // --------------------------------------------------------------------------
  // #assistDevice : assistant d'appairage
  // --------------------------------------------------------------------------

  function pageAssistDevice() {
    // /assistDevice?type=lora de la LiXee-Box : assistant LoRa
    if (A.params().type === 'lora') { window.location.replace('#assistLora'); return; }
    A.setContent(CSS +
      '<div class="container py-4" style="max-width:720px;"><h4>Ajouter un appareil Zigbee</h4>' +
        '<div class="card p-4" id="zb-as"></div></div>');
    var $box = $('#zb-as');
    var baseSeq = null, joined = null, waitStart = 0, timer = null;
    var nextRoom = '';     // piece choisie avant le jumelage
    var PAIR_S = 60;

    function stopTimer() { if (timer) { clearInterval(timer); timer = null; } }
    // Minuterie propre a l'assistant, enregistree aussi aupres de l'application
    // pour etre arretee si l'on quitte la page
    function startTimer(fn) { stopTimer(); timer = A.pageInterval(fn, 2000); }

    function step1() {
      stopTimer();
      $box.html(
        '<h5>1. Pr\u00e9parez l\'appareil</h5>' +
        '<p>Alimentez l\'appareil (piles, secteur) \u00e0 proximit\u00e9 de la passerelle. S\'il a d\u00e9j\u00e0 \u00e9t\u00e9 appair\u00e9 ailleurs, ' +
        'r\u00e9initialisez-le d\'abord (voir sa notice).</p>' +
        '<h5 class="mt-3">2. Choisissez sa pi\u00e8ce (facultatif)</h5>' +
        '<div class="mb-1" style="max-width:320px;">' + roomInput('zb-as-room0', nextRoom) + '</div>' +
        '<p class="small text-muted">\u00c0 choisir maintenant : Home Assistant range l\'appareil dans sa pi\u00e8ce au moment o\u00f9 il le d\u00e9couvre, pas apr\u00e8s.</p>' +
        '<h5 class="mt-3">3. Ouvrez le jumelage</h5>' +
        '<p>La passerelle accepte les nouveaux appareils pendant ' + PAIR_S + ' secondes. Mettez ensuite l\'appareil en mode appairage.</p>' +
        '<button class="btn btn-success btn-lg" id="zb-as-go">Lancer le jumelage</button> ' +
        '<a class="btn btn-outline-secondary" href="#zigbee">Annuler</a>');
      roomSuggest('zb-as-room0');
    }

    function step2() {
      $box.html('<div class="text-center p-3"><div class="spinner-border text-primary" style="width:3rem;height:3rem;"></div>' +
        '<h5 class="mt-3">Recherche d\'appareils\u2026</h5>' +
        '<p>Mettez maintenant l\'appareil en mode appairage.</p>' +
        '<p class="text-muted" id="zb-as-left"></p>' +
        '<button class="btn btn-outline-secondary btn-sm" id="zb-as-more">Prolonger</button> ' +
        '<button class="btn btn-outline-danger btn-sm" id="zb-as-stop">Arr\u00eater</button></div>');
      startTimer(poll);
      poll();
    }

    function step3(c) {
      var j = c.lastJoin || {};
      joined = j;
      var known = !!j.model;
      var elapsed = (Date.now() - waitStart) / 1000;
      var d = { model: j.model, deviceId: j.deviceId, ieee: j.ieee };
      $box.html(
        '<div class="d-flex align-items-center gap-3 mb-3"><div class="zb-head p-0">' + devIcon(d) + '</div>' +
          '<div><h5 class="mb-1 text-success">\u2713 Appareil trouv\u00e9</h5>' +
          '<div class="small">MAC : <b>' + esc(j.ieee) + '</b> - adresse ' + hex4(j.short) + '</div>' +
          '<div class="small">' + (known ? 'Mod\u00e8le : <b>' + esc(j.model) + '</b> ' + esc(j.manufacturer || '') :
            '<span class="spinner-border spinner-border-sm"></span> Identification en cours\u2026') + '</div>' +
          (known ? '<div class="small">' + (j.tmpl ? 'Template disponible : mesures et actions configur\u00e9es automatiquement.' :
            (elapsed > 15 ? '<span class="text-warning">Aucun template pour ce mod\u00e8le : seules les valeurs brutes seront visibles.</span>' : 'Chargement du template\u2026')) + '</div>' : '') +
          '</div></div>' +
        '<div class="mb-3"><label class="form-label" for="zb-as-alias">Nom de l\'appareil</label>' +
          '<input type="text" class="form-control" id="zb-as-alias" maxlength="32" placeholder="ex. Prise salon" value="' + esc(j.alias || '') + '"></div>' +
        '<div class="mb-3"><label class="form-label" for="zb-as-room">Pi\u00e8ce (facultatif)</label>' + roomInput('zb-as-room', j.room || nextRoom) + '</div>' +
        '<button class="btn btn-primary" id="zb-as-save">Enregistrer</button> ' +
        '<button class="btn btn-outline-primary" id="zb-as-again">Ajouter un autre appareil</button>');
      roomSuggest('zb-as-room');
      // Le modele et le template arrivent quelques secondes apres l'annonce
      if (!known || (!j.tmpl && elapsed <= 15)) startTimer(waitModel); else stopTimer();
    }

    function waitModel() {
      $.getJSON('/api/zigbee/coordinator').done(function(c) {
        var j = c.lastJoin || {};
        if (!joined || j.ieee !== joined.ieee) return;
        if (j.model !== joined.model || j.tmpl !== joined.tmpl || (Date.now() - waitStart) / 1000 > 15) {
          var typed = $('#zb-as-alias').val(), room = $('#zb-as-room').val();
          step3(c);
          if (typed) $('#zb-as-alias').val(typed);
          $('#zb-as-room').val(room);      // meme vide : efface par l'utilisateur
        }
      });
    }

    function poll() {
      $.getJSON('/api/zigbee/coordinator').done(function(c) {
        if (baseSeq !== null && c.joinSeq > baseSeq && c.lastJoin) { waitStart = Date.now(); step3(c); return; }
        if (c.permitJoin === 0) {
          stopTimer();
          $box.html('<div class="alert alert-warning">Aucun appareil d\u00e9tect\u00e9 pendant la fen\u00eatre de jumelage.</div>' +
            '<ul class="small"><li>V\u00e9rifiez que l\'appareil est bien en mode appairage (souvent un voyant clignote).</li>' +
            '<li>Rapprochez-le de la passerelle.</li><li>R\u00e9initialisez-le s\'il a d\u00e9j\u00e0 \u00e9t\u00e9 appair\u00e9.</li></ul>' +
            '<button class="btn btn-primary" id="zb-as-go">R\u00e9essayer</button>');
          return;
        }
        $('#zb-as-left').text(c.permitJoin > 0 ? 'Jumelage ouvert encore ' + c.permitJoin + ' s' : 'Jumelage ouvert');
      });
    }

    function open(duration) {
      return post('/api/zigbee/permit_join', { duration: duration, room: nextRoom });
    }

    $box.off('.zbas');
    $box.on('click.zbas', '#zb-as-go', function() {
      var $b = $(this).prop('disabled', true);
      var $r = $('#zb-as-room0');              // absent du bouton Reessayer
      if ($r.length) nextRoom = $.trim($r.val());
      $.getJSON('/api/zigbee/coordinator').done(function(c) {
        baseSeq = c.joinSeq || 0;
        open(PAIR_S).done(step2).fail(function(xhr) { $b.prop('disabled', false); A.showAlert(esc(errMsg(xhr)), 'danger'); });
      }).fail(function() { $b.prop('disabled', false); A.showAlert('Coordinateur injoignable', 'danger'); });
    });
    $box.on('click.zbas', '#zb-as-more', function() { open(PAIR_S); });
    $box.on('click.zbas', '#zb-as-stop', function() { open(0).always(step1); });
    $box.on('click.zbas', '#zb-as-again', function() { step1(); });
    $box.on('click.zbas', '#zb-as-save', function() {
      var alias = $.trim($('#zb-as-alias').val());
      var ieee = joined && joined.ieee;
      if (!ieee) return;
      var go = function() { window.location.hash = '#device?ieee=' + ieee; };
      var room = $.trim($('#zb-as-room').val());
      // Piece videe alors qu'elle etait deja posee : a enregistrer aussi
      var setRoom = !!(room || joined.room || nextRoom);
      if (!alias && !setRoom) { go(); return; }
      // L'un apres l'autre : le nom, puis la piece
      var named = alias ? post('/api/zigbee/alias', { ieee: ieee, alias: alias }) : $.Deferred().resolve().promise();
      named.then(function() {
        return setRoom ? post('/api/zigbee/room', { ieee: ieee, room: room }) : null;
      }).done(function() {
        A.showAlert('Appareil enregistr\u00e9');
        go();
      }).fail(function(xhr) { A.showAlert(esc(errMsg(xhr)), 'danger'); });
    });

    step1();
  }

  // --------------------------------------------------------------------------
  // Enregistrement (remplace les pages placeholder de app.js)
  // --------------------------------------------------------------------------

  A.registerPage('devices', pageDevices);
  A.registerPage('device', pageDevice);
  A.registerPage('configDevice', pageDevice);
  A.registerPage('dashboard', pageDashboard);
  A.registerPage('zigbee', function() { pageZigbee(); });
  A.registerPage('configDevices', function() { pageZigbee('devices'); });
  A.registerPage('configZigbee', function() { pageZigbee('coordinator'); });
  A.registerPage('assistDevice', pageAssistDevice);
  A.registerPage('zigbeeOta', pageZigbeeOta);
  A.registerPage('logs', function() { pageZigbee('console'); });
  A.registerPage('ota', pageZigbeeOta);
})();
