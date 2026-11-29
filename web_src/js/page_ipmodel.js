// ============================================================================
// LiXee-Box - Creer un modele d'appareil IP (#ipModel), depuis Appareils IP
//
// 1. interroger une URL JSON de l'appareil (POST /api/ip/fetch) ;
// 2. choisir le role des champs lus : mesure (marche/arret, puissance, index...),
//    identite (MAC ou numero de serie), nom, detection ;
// 3. ajouter des commandes (URL GET, {value} pour une action a valeur), avec
//    un bouton Tester qui envoie vraiment la commande ;
// 4. enregistrer le modele (POST /api/ip/model -> tpu/ip.json, verifie par la
//    box) et, au choix, ajouter l'appareil (POST /api/ip/add).
// Format des modeles : IP_DEVICES.md (§3, §14).
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  // Roles d'un champ : cluster / attribut ZCL reconnus par le reste de la box
  var ROLES = [
    { k: '',        t: 'Ne pas suivre' },
    { k: 'onoff',   t: 'Marche / arrêt', cl: '0006', at: 0, dev: 'switch' },
    { k: 'power',   t: 'Puissance (W)', cl: '0B04', at: 1291, unit: 'W', dev: 'power', sc: 'measurement' },
    { k: 'voltage', t: 'Tension (V)', cl: '0B04', at: 1285, unit: 'V', scale: 10, coef: 0.1, dev: 'voltage', sc: 'measurement' },
    { k: 'current', t: 'Courant (A)', cl: '0B04', at: 1288, unit: 'A', scale: 1000, coef: 0.001, dev: 'current', sc: 'measurement' },
    { k: 'energy',  t: 'Index d\'énergie', cl: '0702', at: 0, unit: 'Wh', dev: 'energy', sc: 'total_increasing' },
    { k: 'temp',    t: 'Température (°C)', cl: '0402', at: 0, unit: '°C', scale: 100, coef: 0.01, dev: 'temperature', sc: 'measurement', type: 'float' },
    { k: 'hum',     t: 'Humidité (%)', cl: '0405', at: 0, unit: '%', scale: 100, coef: 0.01, dev: 'humidity', sc: 'measurement', type: 'float' },
    { k: 'other',   t: 'Autre valeur' },
    { k: 'mac',     t: 'Identité : adresse MAC' },
    { k: 'serial',  t: 'Identité : numéro de série' },
    { k: 'name',    t: 'Nom de l\'appareil' },
    { k: 'detect',  t: 'Détection du modèle' }
  ];
  var MEASURES = { onoff: 1, power: 1, voltage: 1, current: 1, energy: 1, temp: 1, hum: 1, other: 1 };
  var ACT_ROLES = [
    { k: 'on',     t: 'Allumer (ON)', cmd: 146, val: 1, def: 'ON' },
    { k: 'off',    t: 'Éteindre (OFF)', cmd: 146, val: 0, def: 'OFF' },
    { k: 'toggle', t: 'Basculer', cmd: 146, val: 2, def: 'TOGGLE' },
    { k: 'value',  t: 'Action à valeur ({value})', cmd: 500, def: 'Valeur' },
    { k: 'other',  t: 'Autre action', cmd: 501, def: 'Action' }
  ];
  var MAX_FIELDS = 300;

  var S;                 // etat de la page

  function role(k) { for (var i = 0; i < ROLES.length; i++) if (ROLES[i].k === k) return ROLES[i]; return ROLES[0]; }
  function onPage() { return (window.location.hash.replace('#', '').split('?')[0]) === 'ipModel'; }
  function msg(sel, cls, html) { $(sel).html(html ? '<div class="alert alert-' + cls + ' py-2 mb-0 small">' + html + '</div>' : ''); }

  // ---------------------------------------------------------------- champs
  // Feuilles du JSON : chemins "a.b[0].c" (syntaxe des modeles)
  function flatten(v, prefix, out, skipped) {
    if (out.length >= MAX_FIELDS) return;
    if ($.isArray(v)) {
      for (var i = 0; i < v.length && i < 16; i++) flatten(v[i], prefix + '[' + i + ']', out, skipped);
    } else if (v !== null && typeof v === 'object') {
      Object.keys(v).forEach(function(k) {
        if (/[.\[\]*]/.test(k)) { skipped.push(k); return; }      // illisible avec la syntaxe des chemins
        flatten(v[k], prefix ? prefix + '.' + k : k, out, skipped);
      });
    } else if (prefix) {
      if (prefix.length > 63) skipped.push(prefix);
      else out.push({ path: prefix, value: v });
    }
  }

  // Role propose d'apres le nom et la valeur (identite et nom seulement)
  function guessRole(f) {
    var leaf = f.path.split(/[.\[]/).pop().toLowerCase();
    var v = f.value;
    if (typeof v === 'string' && /^([0-9a-f]{2}[:-]?){5}[0-9a-f]{2}$/i.test(v) && /mac/.test(leaf)) return 'mac';
    if (/(serial|^sn$|^sse$)/.test(leaf) && (typeof v === 'string' || typeof v === 'number')) return 'serial';
    if (/^(name|devicename|friendly_?name|fna)$/.test(leaf) && typeof v === 'string') return 'name';
    return '';
  }

  function lastSegment(p) {
    var s = p.split('.').pop().replace(/\[(\d+)\]/g, ' $1');
    return s.charAt(0).toUpperCase() + s.slice(1);
  }

  function showValue(v) {
    var s = typeof v === 'string' ? '"' + v + '"' : String(v);
    return s.length > 32 ? s.slice(0, 31) + '…' : s;
  }

  function fieldExtra(f, i) {
    var r = S.sel[f.path] || {};
    if (r.role === 'onoff' && typeof f.value === 'string') {
      return '<div class="d-flex gap-1 mt-1"><input class="form-control form-control-sm ipm-on" data-i="' + i + '" placeholder="texte allumé" value="' + esc(r.on || '') + '">' +
             '<input class="form-control form-control-sm ipm-off" data-i="' + i + '" placeholder="texte éteint" value="' + esc(r.off || '') + '"></div>';
    }
    if (r.role === 'energy') {
      return '<select class="form-select form-select-sm mt-1 ipm-eunit" data-i="' + i + '">' +
             '<option value="Wh"' + (r.eunit !== 'kWh' ? ' selected' : '') + '>l\'appareil donne des Wh</option>' +
             '<option value="kWh"' + (r.eunit === 'kWh' ? ' selected' : '') + '>l\'appareil donne des kWh</option></select>';
    }
    if (r.role === 'other') {
      return '<div class="d-flex gap-1 mt-1"><input class="form-control form-control-sm ipm-unit" data-i="' + i + '" placeholder="unité" value="' + esc(r.unit || '') + '" style="max-width:90px">' +
             '<select class="form-select form-select-sm ipm-dec" data-i="' + i + '">' +
             [0, 1, 2, 3].map(function(d) { return '<option value="' + d + '"' + (Number(r.dec || 0) === d ? ' selected' : '') + '>' + d + ' décimale' + (d > 1 ? 's' : '') + '</option>'; }).join('') +
             '</select></div>';
    }
    return '';
  }

  function renderFields() {
    if (!S.fields.length) { $('#ipm-fields').html('<p class="text-muted small mb-0">Interrogez d\'abord l\'appareil.</p>'); return; }
    var opts = function(sel) {
      return ROLES.map(function(r) { return '<option value="' + r.k + '"' + (r.k === sel ? ' selected' : '') + '>' + esc(r.t) + '</option>'; }).join('');
    };
    $('#ipm-fields').html('<div class="table-responsive" style="max-height:480px;overflow:auto"><table class="table table-sm align-middle mb-0 small">' +
      '<thead><tr><th>Champ</th><th>Valeur lue</th><th style="width:30%">Utiliser comme</th><th style="width:24%">Nom affiché</th></tr></thead><tbody>' +
      S.fields.map(function(f, i) {
        var r = S.sel[f.path] || {};
        var measure = MEASURES[r.role];
        return '<tr' + (r.role ? ' class="table-active"' : '') + '><td class="font-monospace">' + esc(f.path) + '</td>' +
          '<td class="text-break">' + esc(showValue(f.value)) + '</td>' +
          '<td><select class="form-select form-select-sm ipm-role" data-i="' + i + '">' + opts(r.role || '') + '</select>' + fieldExtra(f, i) + '</td>' +
          '<td>' + (measure ? '<input class="form-control form-control-sm ipm-name" data-i="' + i + '" maxlength="49" value="' + esc(r.name || '') + '">' : '<span class="text-muted">—</span>') + '</td></tr>';
      }).join('') + '</tbody></table></div>' +
      (S.skipped.length ? '<div class="form-text">Champs ignorés (nom avec . [ ] ou chemin de plus de 63 caractères) : ' + esc(S.skipped.slice(0, 5).join(', ')) + (S.skipped.length > 5 ? '…' : '') + '</div>' : ''));
  }

  // ---------------------------------------------------------------- commandes
  function renderActions() {
    if (!S.actions.length) { $('#ipm-actions').html('<p class="text-muted small mb-2">Aucune commande : l\'appareil sera seulement relevé.</p>'); return; }
    $('#ipm-actions').html('<div class="table-responsive"><table class="table table-sm align-middle mb-2 small"><thead><tr>' +
      '<th style="width:20%">Nom</th><th style="width:22%">Rôle</th><th>URL (GET)</th><th style="width:9%">Valeur</th><th style="width:16%"></th></tr></thead><tbody>' +
      S.actions.map(function(a, i) {
        return '<tr><td><input class="form-control form-control-sm ipm-aname" data-i="' + i + '" maxlength="49" value="' + esc(a.name) + '"></td>' +
          '<td><select class="form-select form-select-sm ipm-arole" data-i="' + i + '">' + ACT_ROLES.map(function(r) {
            return '<option value="' + r.k + '"' + (r.k === a.role ? ' selected' : '') + '>' + esc(r.t) + '</option>'; }).join('') + '</select></td>' +
          '<td><input class="form-control form-control-sm font-monospace ipm-aurl" data-i="' + i + '" maxlength="111" placeholder="/api/set?power=off" value="' + esc(a.url) + '"></td>' +
          '<td>' + (a.role === 'value' ? '<input class="form-control form-control-sm ipm-aval" data-i="' + i + '" inputmode="numeric" value="' + esc(a.value) + '">' : '') + '</td>' +
          '<td class="text-nowrap"><button type="button" class="btn btn-sm btn-outline-secondary ipm-atest" data-i="' + i + '" title="Envoie vraiment la commande à l\'appareil">Tester</button> ' +
          '<button type="button" class="btn btn-sm btn-outline-danger ipm-adel" data-i="' + i + '" aria-label="Retirer">&times;</button>' +
          '<div class="ipm-ares small" data-i="' + i + '"></div></td></tr>';
      }).join('') + '</tbody></table></div>');
  }

  // ---------------------------------------------------------------- modele
  function slug(s) {
    var t = String(s || '').normalize('NFD').replace(/[̀-ͯ]/g, '').replace(/[^A-Za-z0-9._-]+/g, '-').replace(/^-+|-+$/g, '');
    return t.slice(0, 31);
  }

  function round(x) { return Math.round(x * 1e6) / 1e6; }

  /** Modele au format de tp/ip.json, ou {error}. */
  function buildModel() {
    var url = S.path, http = { label: $.trim($('#ipm-label').val()) || 'Appareil IP', vendor: $.trim($('#ipm-vendor').val()),
                              auth: S.auth, poll: [url], detect: [] };
    var status = [], ident = 0, nother = 0, errs = [];
    S.fields.forEach(function(f) {
      var r = S.sel[f.path];
      if (!r || !r.role) return;
      if (r.role === 'mac' || r.role === 'serial') { http[r.role] = { url: url, path: f.path }; http.detect.push({ url: url, path: f.path }); ident++; return; }
      if (r.role === 'name') { http.name = { url: url, path: f.path }; return; }
      if (r.role === 'detect') { http.detect.push({ url: url, path: f.path }); return; }
      var R = role(r.role), name = $.trim(r.name || '') || lastSegment(f.path);
      var s = { name: name, cluster: R.cl || 'FF10', attribut: R.cl ? R.at : nother++, json: f.path, visible: 1 };
      if (r.role !== 'onoff') s.type = R.type || 'numeric';
      if (R.unit) s.unit = R.unit;
      if (R.scale) { s.scale = R.scale; s.coefficient = R.coef; }
      if (R.dev) s.mqtt_device_class = R.dev;
      if (R.sc) s.mqtt_state_class = R.sc;
      if (r.role === 'energy' && r.eunit === 'kWh') s.scale = 1000;
      if (r.role === 'onoff' && typeof f.value === 'string') {
        if (!r.on || !r.off) errs.push('« ' + name + ' » : textes allumé et éteint requis');
        else { s.map = {}; s.map[r.on] = 1; s.map[r.off] = 0; }
      }
      if (r.role === 'other') {
        var d = Number(r.dec || 0);
        if (r.unit) s.unit = r.unit;
        if (d > 0) { s.scale = Math.pow(10, d); s.coefficient = round(Math.pow(10, -d)); s.type = 'float'; }
      }
      status.push(s);
    });
    var actions = [], nextOther = 501;
    S.actions.forEach(function(a) {
      if (!$.trim(a.url)) return;
      var R = ACT_ROLES.filter(function(x) { return x.k === a.role; })[0];
      var x = { name: $.trim(a.name) || R.def, command: R.cmd, endpoint: 1, value: R.val, http: $.trim(a.url) };
      if (a.role === 'value') {
        x.value = Number(a.value) || 0;
        if (x.http.indexOf('{value}') < 0) errs.push('« ' + x.name + ' » : l\'URL doit contenir {value}');
      }
      if (a.role === 'other') { x.command = nextOther++; x.value = 1; }
      actions.push(x);
    });
    if (ident !== 1) errs.push('Choisir un champ d\'identité (adresse MAC ou numéro de série), et un seul');
    if (status.length > 16) errs.push('16 valeurs au plus');
    if (actions.length > 8) errs.push('8 commandes au plus');
    if (errs.length) return { error: errs };
    return { model: { http: http, status: status, action: actions } };
  }

  function currentKey() {
    var k = $.trim($('#ipm-key').val());
    return k || slug($('#ipm-label').val());
  }

  // ---------------------------------------------------------------- actions de la page
  function query() {
    S.ip = $.trim($('#ipm-ip').val());
    S.port = Number($('#ipm-port').val()) || 80;
    S.path = $.trim($('#ipm-path').val()) || '/';
    S.auth = $('#ipm-auth').val();
    S.user = $.trim($('#ipm-user').val());
    S.pass = $('#ipm-pass').val();
    if (!S.ip) { msg('#ipm-qmsg', 'warning', 'Saisissez l\'adresse IP de l\'appareil.'); return; }
    if (S.path.charAt(0) !== '/') S.path = '/' + S.path;
    $('#ipm-query').prop('disabled', true);
    msg('#ipm-qmsg', 'info', 'Interrogation…');
    A.postJSON('/api/ip/fetch', { ip: S.ip, port: S.port, path: S.path, auth: S.auth, user: S.user, pass: S.pass })
      .then(function(r) {
        if (!onPage()) return;
        if (!r.ok) { msg('#ipm-qmsg', 'danger', esc(r.message || 'Échec')); return; }
        if (r.json === undefined) {
          msg('#ipm-qmsg', 'warning', 'L\'appareil répond, mais pas en JSON (' + Math.round(r.size || 0) + ' octets) : essayez une autre URL de son API.');
          return;
        }
        var out = [], skipped = [];
        flatten(r.json, '', out, skipped);
        S.fields = out;
        S.skipped = skipped;
        S.sel = {};
        out.forEach(function(f) { var g = guessRole(f); if (g) S.sel[f.path] = { role: g }; });
        msg('#ipm-qmsg', 'success', 'JSON reçu : ' + (r.size >= 1024 ? (r.size / 1024).toFixed(1) + ' Ko' : r.size + ' octets') +
            ' en ' + (r.ms / 1000).toFixed(2) + ' s, ' + out.length + ' champ' + (out.length > 1 ? 's' : '') +
            (out.length >= MAX_FIELDS ? ' (limité à ' + MAX_FIELDS + ' : filtrez l\'URL si l\'API le permet)' : '') + '.');
        renderFields();
      }, function(xhr) { msg('#ipm-qmsg', 'danger', esc(A.apiErrorText(xhr))); })
      .always(function() { $('#ipm-query').prop('disabled', false); });
  }

  function testAction(i) {
    var a = S.actions[i];
    var url = $.trim(a.url).replace('{value}', String(Number(a.value) || 0));
    var $r = $('.ipm-ares[data-i="' + i + '"]');
    if (!S.ip || !url) { $r.html('<span class="text-danger">Adresse ou URL manquante</span>'); return; }
    if (!window.confirm('Envoyer vraiment « ' + url + ' » à ' + S.ip + ' ?')) return;
    $r.text('…');
    A.postJSON('/api/ip/fetch', { ip: S.ip, port: S.port, path: url, auth: S.auth, user: S.user, pass: S.pass })
      .then(function(r) { $r.html(r.ok ? '<span class="text-success">OK (' + r.ms + ' ms)</span>' : '<span class="text-danger">' + esc(r.message || 'échec') + '</span>'); },
            function(xhr) { $r.html('<span class="text-danger">' + esc(A.apiErrorText(xhr)) + '</span>'); });
  }

  function save(andAdd) {
    var b = buildModel();
    if (b.error) { msg('#ipm-smsg', 'warning', b.error.map(esc).join('<br>')); return; }
    var key = currentKey();
    if (!/^[A-Za-z0-9._-]{1,31}$/.test(key)) { msg('#ipm-smsg', 'warning', 'Clé du modèle : lettres, chiffres, - _ . (31 au plus).'); return; }
    $('#ipm-save, #ipm-save-add').prop('disabled', true);
    A.postJSON('/api/ip/model', { key: key, model: b.model }).then(function(r) {
      if (!andAdd) { msg('#ipm-smsg', 'success', esc(r.message || 'Modèle enregistré')); return; }
      var p = { ip: S.ip, port: S.port, model: key, user: S.user, pass: S.pass,
                interval: Number($('#ipm-interval').val()) || 30, alias: $.trim($('#ipm-alias').val()) };
      return A.postJSON('/api/ip/add', p).then(function() {
        A.showAlert('Appareil ajouté avec le modèle ' + esc(key));
        window.location.hash = '#ipDevices';
      }, function(xhr) {
        msg('#ipm-smsg', 'warning', esc(r.message || 'Modèle enregistré') + '<br>Ajout de l\'appareil impossible : ' + esc(A.apiErrorText(xhr)));
      });
    }, function(xhr) { msg('#ipm-smsg', 'danger', esc(A.apiErrorText(xhr))); })
      .always(function() { $('#ipm-save, #ipm-save-add').prop('disabled', false); });
  }

  // ---------------------------------------------------------------- page
  function page() {
    S = { ip: '', port: 80, path: '/', auth: 'none', user: '', pass: '', fields: [], skipped: [], sel: {},
          actions: [] };
    var card = function(n, title, body) {
      return '<div class="card shadow-sm mb-3"><div class="card-body"><h6 class="card-title d-flex align-items-center gap-2">' +
        '<span class="badge rounded-pill bg-primary">' + n + '</span>' + title + '</h6>' + body + '</div></div>';
    };
    A.setContent((A.ipLayoutOpen ? A.ipLayoutOpen('models') : '<div>') + '<div class="py-1">' +   // menu des pages Appareils IP
      '<div class="d-flex justify-content-between align-items-center mb-2"><h4 class="mb-0">Créer un modèle d\'appareil IP</h4>' +
        '<a href="#ipDevices" class="btn btn-sm btn-outline-secondary">Retour</a></div>' +
      '<p class="text-muted small">Pour un appareil qui a une API HTTP locale en JSON et que la box ne connaît pas encore. ' +
        'Le modèle va dans vos modèles personnels (<code>tpu/ip.json</code>) : jamais écrasé par une mise à jour.</p>' +
      card(1, 'Interroger l\'appareil',
        '<div class="row g-2 align-items-end">' +
          '<div class="col-md-3"><label class="form-label small mb-0">Adresse IP</label><input class="form-control" id="ipm-ip" placeholder="192.168.1.60"></div>' +
          '<div class="col-md-1"><label class="form-label small mb-0">Port</label><input class="form-control" id="ipm-port" inputmode="numeric" value="80"></div>' +
          '<div class="col-md-5"><label class="form-label small mb-0">URL de l\'API (JSON)</label><input class="form-control font-monospace" id="ipm-path" placeholder="/api/status" maxlength="111"></div>' +
          '<div class="col-md-3"><button type="button" class="btn btn-primary w-100" id="ipm-query">Interroger</button></div>' +
          '<div class="col-md-3"><label class="form-label small mb-0">Authentification</label><select class="form-select" id="ipm-auth">' +
            '<option value="none">Aucune</option><option value="basic">Basic</option><option value="digest">Digest</option><option value="tasmota">Tasmota</option></select></div>' +
          '<div class="col-md-3"><label class="form-label small mb-0">Utilisateur</label><input class="form-control" id="ipm-user" autocomplete="off"></div>' +
          '<div class="col-md-3"><label class="form-label small mb-0">Mot de passe</label><input type="password" class="form-control" id="ipm-pass" autocomplete="new-password"></div>' +
        '</div>' +
        '<div class="form-text">HTTP simple, réponse de 8 Ko au plus : si l\'API propose un filtre (<code>?filter=</code>), limitez aux champs utiles. ' +
          'Cette URL sera aussi celle des relevés.</div>' +
        '<div class="mt-2" id="ipm-qmsg"></div>') +
      card(2, 'Choisir les valeurs à suivre',
        '<p class="small text-muted mb-2">Une identité est obligatoire (adresse MAC, sinon numéro de série) : elle reconnaît l\'appareil même si son IP change. ' +
          '« Détection du modèle » : champs qui doivent exister pour que la box reconnaisse ce type d\'appareil.</p>' +
        '<div id="ipm-fields"></div>') +
      card(3, 'Ajouter des commandes',
        '<div id="ipm-actions"></div>' +
        '<button type="button" class="btn btn-sm btn-outline-primary" id="ipm-aadd">Ajouter une commande</button>' +
        '<div class="form-text">Requêtes HTTP GET. « Allumer » et « Éteindre » servent aux règles, au délestage et à Matter. ' +
          'Action à valeur : <code>{value}</code> dans l\'URL est remplacé par la valeur demandée. ' +
          'Les appareils pilotés seulement en POST ou par WebSocket (beaucoup de TV) ne peuvent pas encore être commandés.</div>') +
      card(4, 'Enregistrer',
        '<div class="row g-2">' +
          '<div class="col-md-5"><label class="form-label small mb-0">Nom du modèle</label><input class="form-control" id="ipm-label" maxlength="47" placeholder="TV TCL du salon"></div>' +
          '<div class="col-md-4"><label class="form-label small mb-0">Clé</label><input class="form-control font-monospace" id="ipm-key" maxlength="31" placeholder="automatique"></div>' +
          '<div class="col-md-3"><label class="form-label small mb-0">Fabricant</label><input class="form-control" id="ipm-vendor" maxlength="23" placeholder="TCL"></div>' +
          '<div class="col-md-5"><label class="form-label small mb-0">Nom de l\'appareil (facultatif)</label><input class="form-control" id="ipm-alias" placeholder="TV salon"></div>' +
          '<div class="col-md-3"><label class="form-label small mb-0">Relevé toutes les (s)</label><input class="form-control" id="ipm-interval" inputmode="numeric" value="30"></div>' +
        '</div>' +
        '<div class="d-flex flex-wrap gap-2 mt-3"><button type="button" class="btn btn-outline-secondary" id="ipm-json">Voir le JSON du modèle</button>' +
          '<button type="button" class="btn btn-outline-primary" id="ipm-save">Enregistrer le modèle</button>' +
          '<button type="button" class="btn btn-primary" id="ipm-save-add">Enregistrer et ajouter l\'appareil</button></div>' +
        '<pre class="small bg-light border rounded p-2 mt-2" id="ipm-json-view" style="display:none;max-height:360px;overflow:auto"></pre>' +
        '<div class="mt-2" id="ipm-smsg"></div>') +
      '</div>' + (A.ipLayoutOpen ? A.ipLayoutClose : '</div>'));

    renderFields();
    renderActions();

    $('#ipm-query').on('click', query);
    $('#ipm-path, #ipm-ip').on('keydown', function(e) { if (e.key === 'Enter') query(); });
    $('#ipm-label').on('input', function() { $('#ipm-key').attr('placeholder', slug(this.value) || 'automatique'); });

    var $c = $('#page-content');
    $c.off('.ipm');
    $c.on('change.ipm', '.ipm-role', function() {
      var f = S.fields[$(this).data('i')], k = this.value;
      var prev = S.sel[f.path] || {};
      S.sel[f.path] = { role: k, name: prev.name || (MEASURES[k] ? lastSegment(f.path) : ''),
                        on: prev.on || (k === 'onoff' && typeof f.value === 'string' ? f.value : ''), off: prev.off || '' };
      if (k === 'mac' || k === 'serial') {
        // Une seule identite
        Object.keys(S.sel).forEach(function(p) { if (p !== f.path && (S.sel[p].role === 'mac' || S.sel[p].role === 'serial')) S.sel[p].role = ''; });
      }
      renderFields();
    });
    $c.on('input.ipm', '.ipm-name', function() { S.sel[S.fields[$(this).data('i')].path].name = this.value; });
    $c.on('input.ipm', '.ipm-on', function() { S.sel[S.fields[$(this).data('i')].path].on = this.value; });
    $c.on('input.ipm', '.ipm-off', function() { S.sel[S.fields[$(this).data('i')].path].off = this.value; });
    $c.on('change.ipm', '.ipm-eunit', function() { S.sel[S.fields[$(this).data('i')].path].eunit = this.value; });
    $c.on('input.ipm', '.ipm-unit', function() { S.sel[S.fields[$(this).data('i')].path].unit = this.value; });
    $c.on('change.ipm', '.ipm-dec', function() { S.sel[S.fields[$(this).data('i')].path].dec = this.value; });

    $('#ipm-aadd').on('click', function() {
      if (S.actions.length >= 8) return;
      S.actions.push({ name: '', role: S.actions.length ? 'off' : 'on', url: '', value: '' });
      renderActions();
    });
    $c.on('input.ipm', '.ipm-aname', function() { S.actions[$(this).data('i')].name = this.value; });
    $c.on('input.ipm', '.ipm-aurl', function() { S.actions[$(this).data('i')].url = this.value; });
    $c.on('input.ipm', '.ipm-aval', function() { S.actions[$(this).data('i')].value = this.value; });
    $c.on('change.ipm', '.ipm-arole', function() { S.actions[$(this).data('i')].role = this.value; renderActions(); });
    $c.on('click.ipm', '.ipm-adel', function() { S.actions.splice($(this).data('i'), 1); renderActions(); });
    $c.on('click.ipm', '.ipm-atest', function() { testAction($(this).data('i')); });

    $('#ipm-json').on('click', function() {
      var b = buildModel();
      var $v = $('#ipm-json-view');
      if ($v.is(':visible')) { $v.hide(); return; }
      var o = {};
      o[currentKey() || 'modele'] = b.error ? b.error : [b.model];
      $v.text(JSON.stringify(o, null, 1)).show();
    });
    $('#ipm-save').on('click', function() { save(false); });
    $('#ipm-save-add').on('click', function() { save(true); });
  }

  A.registerPage('ipModel', page);
})();
