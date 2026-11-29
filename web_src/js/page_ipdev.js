// ============================================================================
// LiXee-Box - Appareils IP, meme dessin que les pages LoRa et Zigbee
//   #ipDevices         fiches des appareils (etat, mesures, actions)
//   #ipAdd             ajout d'un appareil : adresse, detection, nom
//   #ipEdit?id=        modification (adresse, modele, identifiants, releve)
//   #ipConfig          module actif, modeles personnels, Freebox, paquets
// Les mesures et les actions apparaissent aussi dans Appareils, les regles et
// les groupes d'actions. API : /api/ip/* (components/webserver/web_ipdev.cpp),
// mesures des fiches : /api/zigbee/cards (appareils IP compris).
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  var SPINNER = '<div class="text-center p-3"><div class="spinner-border" role="status"></div></div>';

  // Icones (trace de type "feather", couleur du texte)
  function svg(inner, size) {
    size = size || 16;
    return '<svg xmlns="http://www.w3.org/2000/svg" width="' + size + '" height="' + size + '" viewBox="0 0 24 24" fill="none" ' +
      'stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" style="width:' + size + 'px;">' + inner + '</svg>';
  }
  var P_SERVER = '<rect x="2" y="2" width="20" height="8" rx="2"/><rect x="2" y="14" width="20" height="8" rx="2"/><line x1="6" y1="6" x2="6.01" y2="6"/><line x1="6" y1="18" x2="6.01" y2="18"/>';
  var P_LAYERS = '<polygon points="12 2 2 7 12 12 22 7 12 2"/><polyline points="2 17 12 22 22 17"/><polyline points="2 12 12 17 22 12"/>';
  var P_REFRESH = '<polyline points="23 4 23 10 17 10"/><polyline points="1 20 1 14 7 14"/><path d="M3.51 9a9 9 0 0 1 14.85-3.36L23 10M1 14l4.64 4.36A9 9 0 0 0 20.49 15"/>';
  var P_ZAP = '<polygon points="13 2 3 14 12 14 11 22 21 10 12 10 13 2"/>';
  var P_POWER = '<path d="M18.36 6.64a9 9 0 1 1-12.73 0"/><line x1="12" y1="2" x2="12" y2="12"/>';
  var P_CLOUD = '<path d="M18 10h-1.26A8 8 0 1 0 9 20h9a5 5 0 0 0 0-10z"/>';
  var P_THERMO = '<path d="M14 14.76V3.5a2.5 2.5 0 0 0-5 0v11.26a4.5 4.5 0 1 0 5 0z"/>';
  function ico(name) { return (A.ICONS && A.ICONS[name]) || ''; }

  function errMsg(xhr, fallback) {
    return A.apiErrorMsg ? A.apiErrorMsg(xhr, fallback) : esc(fallback || 'Erreur');
  }

  function msg(sel, cls, html) {
    $(sel).html(html ? '<div class="alert alert-' + cls + ' py-2 mb-0">' + html + '</div>' : '');
  }

  function fmtAge(s) {
    if (s == null || s < 0) return 'jamais';
    if (s < 90) return s + ' s';
    if (s < 5400) return Math.round(s / 60) + ' min';
    return Math.round(s / 3600) + ' h';
  }

  function fmtInterval(s) {
    s = Number(s) || 0;
    return s >= 120 && s % 60 === 0 ? (s / 60) + ' min' : s + ' s';
  }

  function hashParam(k) {
    var q = (window.location.hash.split('?')[1] || '').split('&');
    for (var i = 0; i < q.length; i++) {
      var kv = q[i].split('=');
      if (kv[0] === k) return decodeURIComponent(kv[1] || '');
    }
    return '';
  }

  // Menu lateral Appareils / Config / Modeles (comme LoRa)
  function layout(active, title, inner) {
    function btn(hash, icon, label, key) {
      return '<a href="#' + hash + '" style="width:100px;height:64px;" class="btn btn-primary mb-1' +
        (active === key ? ' disabled' : '') + '">' + icon + '<br> ' + label + '</a>&nbsp;';
    }
    return '<div class="row p-4 justify-content-md-center">' +
      '<div class="col-sm-2"><div class="btn-group-horizontal">' +
        btn('ipDevices', svg(P_SERVER), 'Appareils', 'devices') +
        btn('ipConfig', ico('gear') || svg(P_LAYERS), 'Config', 'config') +
        btn('ipModel', svg(P_LAYERS), 'Modèles', 'models') +
      '</div></div>' +
      '<div class="col-sm-10"><h4>' + title + '</h4>' + inner + '</div></div>';
  }

  var models = [];
  function loadModels() {
    return $.getJSON('/api/ip/models').then(function(m) { models = m || []; return models; });
  }
  function modelOf(key) {
    for (var i = 0; i < models.length; i++) if (models[i].key === key) return models[i];
    return null;
  }
  function modelOptions(sel) {
    return '<option value="">Détection automatique</option>' + models.filter(function(m) { return !m.service; }).map(function(m) {
      return '<option value="' + esc(m.key) + '"' + (m.key === sel ? ' selected' : '') + '>' + esc(m.label) + '</option>';
    }).join('');
  }

  // Service Internet d'un paquet (Meteo...) : pas d'adresse IP a modifier
  function isService(d) { var m = modelOf(d.model); return !!(m && m.service); }

  function cardIcon(d) {
    var p = isService(d) ? P_CLOUD : d.energy ? P_ZAP : d.onoff ? P_POWER : d.temperature ? P_THERMO : P_SERVER;
    return '<span class="me-2" style="color:#0f70b7;display:inline-flex;vertical-align:middle;">' + svg(p, 36) + '</span>';
  }

  function stateBadge(d) {
    if (!d.polls) return '<span class="badge bg-secondary">en attente</span>';
    if (d.online) return '<span class="badge bg-success">en ligne</span>';
    return '<span class="badge bg-danger" title="' + esc(d.lastError || '') + '">injoignable</span>';
  }

  // ==========================================================================
  // PAGE : fiches des appareils
  // ==========================================================================
  var openDetails = {};
  var devices = [];

  function pageDevices() {
    A.setContent(layout('devices', 'Config appareils IP',
      '<div class="d-flex justify-content-end">' +
        '<a class="btn btn-primary mb-1" href="#ipAdd" style="width:120px;height:64px;">' + ico('plus') + '<br> Ajouter</a>' +
      '</div><div id="ipd-msg" class="my-2"></div><div id="ipd-body">' + SPINNER + '</div>'));
    loadModels().always(load);
    A.pageInterval(load, 10000);

    var $b = $('#ipd-body');
    $b.on('click', '.ipd-poll', function() {
      var id = $(this).attr('data-id');
      A.postJSON('/api/ip/poll', { id: id }).then(function() { setTimeout(load, 1500); });
    });
    $b.on('click', '.ipd-del', function() {
      var id = $(this).attr('data-id');
      var d = devices.filter(function(x) { return x.id === id; })[0] || {};
      var extra = isService(d) ? '\nCe service revient si son paquet est réinstallé (Config > Modules).' : '';
      if (!confirm('Supprimer l\'appareil « ' + (d.alias || d.label || id) + ' » ?\nSa fiche et ses valeurs sont aussi effacées.' + extra)) return;
      A.postJSON('/api/ip/delete', { id: id, removeData: true }).then(load, function(xhr) {
        msg('#ipd-msg', 'danger', errMsg(xhr, 'Suppression impossible'));
      });
    });
  }

  function load() {
    $.when($.getJSON('/api/ip/devices'), $.getJSON('/api/zigbee/cards')).done(function(a, b) {
      render(a[0] || {}, (b[0] && b[0].devices) || []);
    }).fail(function(xhr) {
      $('#ipd-body').html('<div class="alert alert-danger">' + errMsg(xhr, 'Erreur de chargement') + '</div>');
    });
  }

  function row(label, value, style) {
    return '<tr><td style="color:#6c757d;font-weight:500;">' + label + '</td>' +
      '<td style="font-family:Courier New,monospace;text-align:right;' + (style || '') + '">' + value + '</td></tr>';
  }

  function render(st, cards) {
    var body = $('#ipd-body');
    if (!body.length) return;
    body.find('details[data-id]').each(function() { openDetails[$(this).attr('data-id')] = this.open; });
    if (!st.enabled) {
      body.html('<div class="text-center p-4" style="font-size:20px;font-weight:bold;">Module Appareils IP inactif</div>' +
        '<p class="text-center"><a href="#ipConfig">L\'activer dans Config</a></p>');
      return;
    }
    devices = st.devices || [];
    if (!devices.length) {
      body.html('<div class="text-center p-4" style="font-size:22px;font-weight:bold;">Aucun appareil IP</div>' +
        '<p class="text-center"><a href="#ipAdd">Ajouter un appareil</a></p>');
      return;
    }
    var byId = {};
    cards.forEach(function(c) { if (c.ip) byId[String(c.ieee).toUpperCase()] = c; });

    var html = '<h5>Liste des appareils</h5><div class="row g-4" style="font-size:12px;">';
    devices.forEach(function(d) {
      var m = modelOf(d.model) || {}, svc = !!m.service, fiche = '#device?ieee=' + encodeURIComponent(d.id);
      var ageColor = !d.online || d.age < 0 ? 'color:#c0392b;' : 'color:#27ae60;';
      html += '<div class="col-12 col-sm-6 col-md-4 col-lg-3"><div class="card h-100 border-0 shadow-sm" style="border-radius:12px;">' +
        '<div class="card-header bg-white border-0" style="font-weight:600;font-size:14px;">' +
          '<a href="' + fiche + '" style="color:#222;text-decoration:none;">' + cardIcon(d) + esc(d.alias || d.label) + '</a>' +
        '</div><div class="card-body" style="padding:12px 16px;"><table style="width:100%;font-size:12px;">' +
        (m.vendor ? row('Fabricant', esc(m.vendor)) : '') +
        row('Mod&egrave;le', esc(d.label || d.model)) +
        (svc ? row('Service', esc(d.ip)) + (m.pkg ? row('Paquet', esc(m.pkg)) : '')
             : row('Adresse', esc(d.ip) + (d.port && d.port !== 80 ? ':' + esc(d.port) : ''))) +
        row('Relev&eacute;', fmtInterval(d.interval)) +
        row('Dernier relev&eacute;', fmtAge(d.age), ageColor) +
        row('&Eacute;tat', stateBadge(d)) +
        '</table>';
      if (d.lastError && !d.online) html += '<div class="text-danger mt-1">' + esc(d.lastError) + '</div>';

      var c = byId[String(d.id).toUpperCase()], states = (c && c.states) || [];
      if (states.length) {
        html += '<details data-id="' + esc(d.id) + '"' + (openDetails[d.id] ? ' open' : '') + ' style="margin-top:10px;">' +
          '<summary style="cursor:pointer;color:#0f70b7;font-weight:600;">Mesures (' + states.length + ')</summary>' +
          '<table class="table table-sm mb-0" style="font-size:12px;">';
        states.forEach(function(s) {
          html += '<tr><td>' + esc(s.n) + '</td><td style="text-align:right;font-family:Courier New,monospace;">' +
            esc(s.v === '' ? '-' : s.v) + (s.u ? ' ' + esc(s.u) : '') + '</td></tr>';
        });
        html += '</table></details>';
      }

      html += '<div class="d-flex flex-wrap gap-1 mt-3 pt-3" style="border-top:1px solid #e9ecef;">' +
          '<a href="' + fiche + '" class="btn btn-info btn-sm text-white" title="Fiche appareil">' + ico('pen') + '</a>' +
          '<button class="btn btn-secondary btn-sm ipd-poll" data-id="' + esc(d.id) + '" title="Relever maintenant">' + svg(P_REFRESH) + '</button>' +
          (svc ? '' : '<a href="#ipEdit?id=' + encodeURIComponent(d.id) + '" class="btn btn-warning btn-sm" title="Modifier (adresse, identifiants, relevé)">' + ico('gear') + '</a>') +
          '<button class="btn btn-danger btn-sm ipd-del" data-id="' + esc(d.id) + '" title="Supprimer">' + ico('trash') + '</button>' +
        '</div>' +
        (svc ? '<div class="text-muted mt-2">Réglages du service : <a href="#configModules">Config &gt; Modules</a></div>' : '') +
        '</div></div></div>';
    });
    html += '</div>';
    body.html(html);
  }

  // ==========================================================================
  // PAGE : ajout d'un appareil (adresse, detection, nom)
  // ==========================================================================
  function pageAdd() {
    A.setContent(layout('add', 'Ajouter un appareil IP',
      '<div class="card p-4" style="max-width:720px;">' +
        '<h5>1. Adresse de l\'appareil</h5>' +
        '<div class="row g-2 align-items-end">' +
          '<div class="col-sm-5"><label class="form-label small mb-0">Adresse IP</label><input class="form-control" id="ipa-ip" placeholder="192.168.1.50"></div>' +
          '<div class="col-sm-2"><label class="form-label small mb-0">Port</label><input class="form-control" id="ipa-port" inputmode="numeric" value="80"></div>' +
          '<div class="col-sm-5 text-end"><button type="button" class="btn btn-primary" id="ipa-probe">Détecter</button></div>' +
          '<div class="col-sm-5"><label class="form-label small mb-0">Utilisateur</label><input class="form-control" id="ipa-user" placeholder="si protégé" autocomplete="off"></div>' +
          '<div class="col-sm-5"><label class="form-label small mb-0">Mot de passe</label><input type="password" class="form-control" id="ipa-pass" autocomplete="new-password"></div>' +
        '</div>' +
        '<div class="form-text">Shelly Gen2/Plus protégé : utilisateur <b>admin</b>. Tasmota : utilisateur <b>admin</b> et le mot de passe web. ' +
          'Shelly Gen1 : identifiants de la « restricted login ». Freebox : <a href="#freebox">page Freebox</a>.</div>' +
        '<div class="mt-2" id="ipa-probe-msg"></div>' +
        '<div id="ipa-step2" style="display:none;">' +
          '<hr><h5>2. Appareil</h5>' +
          '<div class="row g-2 align-items-end">' +
            '<div class="col-sm-6"><label class="form-label small mb-0">Modèle</label><select class="form-select" id="ipa-model"></select></div>' +
            '<div class="col-sm-6"><label class="form-label small mb-0">Nom</label><input class="form-control" id="ipa-alias" placeholder="nom lu sur l\'appareil sinon"></div>' +
            '<div class="col-sm-4"><label class="form-label small mb-0">Relevé toutes les (s)</label><input class="form-control" id="ipa-interval" inputmode="numeric" value="15"></div>' +
            '<div class="col-sm-8 text-end"><a class="btn btn-link" href="#ipDevices">Annuler</a> <button type="button" class="btn btn-success" id="ipa-add">Ajouter</button></div>' +
          '</div>' +
          '<div class="form-text">Modèle absent de la liste ? <a href="#ipModel">Créer un modèle</a> à partir de son API.</div>' +
          '<div class="mt-2" id="ipa-add-msg"></div>' +
        '</div>' +
        '<div class="mt-3" id="ipa-skip"><a href="#" id="ipa-manual">Choisir le modèle sans détection</a></div>' +
      '</div>'));

    loadModels().then(function() { $('#ipa-model').html(modelOptions('')); });
    function step2() { $('#ipa-step2').show(); $('#ipa-skip').hide(); }
    function base() {
      return { ip: $.trim($('#ipa-ip').val()), port: Number($('#ipa-port').val()) || 80,
               user: $.trim($('#ipa-user').val()), pass: $('#ipa-pass').val() };
    }
    $('#ipa-manual').on('click', function(e) { e.preventDefault(); step2(); });
    $('#ipa-probe').on('click', function() {
      var p = base();
      if (!p.ip) { msg('#ipa-probe-msg', 'warning', 'Saisissez l\'adresse IP de l\'appareil.'); return; }
      var $b = $(this).prop('disabled', true);
      msg('#ipa-probe-msg', 'info', 'Détection en cours…');
      A.postJSON('/api/ip/probe', p).then(function(r) {
        step2();
        if (!r.ok) {
          msg('#ipa-probe-msg', 'warning', esc(r.error || 'Appareil non reconnu') + ' : choisissez son modèle.');
          return;
        }
        $('#ipa-model').val(r.model);
        if (!$('#ipa-alias').val() && r.name) $('#ipa-alias').val(r.name);
        msg('#ipa-probe-msg', r.known ? 'warning' : 'success', '<b>' + esc(r.label) + '</b>' +
          (r.name ? ' « ' + esc(r.name) + ' »' : '') + (r.mac ? ' · MAC ' + esc(r.mac) : '') +
          (r.known ? ' · déjà ajouté' : ' · reconnu'));
      }, function(xhr) { msg('#ipa-probe-msg', 'danger', errMsg(xhr, 'Détection impossible')); })
        .always(function() { $b.prop('disabled', false); });
    });
    $('#ipa-add').on('click', function() {
      var p = base();
      if (!p.ip) { msg('#ipa-add-msg', 'warning', 'Saisissez l\'adresse IP de l\'appareil.'); return; }
      p.model = $('#ipa-model').val();
      p.alias = $.trim($('#ipa-alias').val());
      p.interval = Number($('#ipa-interval').val()) || 15;
      var $b = $(this).prop('disabled', true);
      msg('#ipa-add-msg', 'info', 'Ajout en cours…');
      A.postJSON('/api/ip/add', p).then(function(r) {
        $('#ipa-step2 .row, #ipa-step2 .form-text').hide();
        msg('#ipa-add-msg', 'success', esc(r.message || 'Appareil ajouté') +
          '<div class="mt-2"><a class="btn btn-sm btn-primary" href="#device?ieee=' + esc(r.id) + '">Voir la fiche</a> ' +
          '<a class="btn btn-sm btn-outline-primary" href="#ipDevices">Liste des appareils</a> ' +
          '<button type="button" class="btn btn-sm btn-link" id="ipa-again">Ajouter un autre appareil</button></div>');
        $('#ipa-again').on('click', pageAdd);
      }, function(xhr) { msg('#ipa-add-msg', 'danger', errMsg(xhr, 'Ajout impossible')); })
        .always(function() { $b.prop('disabled', false); });
    });
  }

  // ==========================================================================
  // PAGE : modification d'un appareil
  // ==========================================================================
  function pageEdit() {
    var id = hashParam('id');
    A.setContent(layout('edit', 'Modifier un appareil IP', '<div class="card p-4" style="max-width:720px;" id="ipe-card">' + SPINNER + '</div>'));
    $.when(loadModels(), $.getJSON('/api/ip/devices')).done(function(m, r) {
      var d = ((r[0] && r[0].devices) || []).filter(function(x) { return x.id === id; })[0];
      if (!d) {
        $('#ipe-card').html('<div class="alert alert-warning mb-0">Appareil introuvable. <a href="#ipDevices">Retour à la liste</a></div>');
        return;
      }
      $('#ipe-card').html(
        '<h5>' + esc(d.alias || d.label) + '</h5>' +
        '<div class="row g-2">' +
          '<div class="col-sm-5"><label class="form-label small mb-0">Adresse IP</label><input class="form-control" name="ip" value="' + esc(d.ip) + '"></div>' +
          '<div class="col-sm-2"><label class="form-label small mb-0">Port</label><input class="form-control" name="port" inputmode="numeric" value="' + esc(d.port || 80) + '"></div>' +
          '<div class="col-sm-5"><label class="form-label small mb-0">Modèle</label><select class="form-select" name="model">' + modelOptions(d.model) + '</select></div>' +
          '<div class="col-sm-5"><label class="form-label small mb-0">Utilisateur</label><input class="form-control" name="user" value="' + esc(d.user || '') + '" autocomplete="off"></div>' +
          '<div class="col-sm-5"><label class="form-label small mb-0">Mot de passe</label><input type="password" class="form-control" name="pass" placeholder="' +
            (d.hasPass ? 'inchangé' : 'aucun') + '" autocomplete="new-password"></div>' +
          '<div class="col-sm-2"><label class="form-label small mb-0">Relevé (s)</label><input class="form-control" name="interval" inputmode="numeric" value="' + esc(d.interval || 15) + '"></div>' +
        '</div>' +
        '<div class="form-text">Le nom se change dans la <a href="#device?ieee=' + esc(d.id) + '">fiche de l\'appareil</a>.</div>' +
        '<div class="mt-3 text-end"><a class="btn btn-link" href="#ipDevices">Annuler</a> <button type="button" class="btn btn-success" id="ipe-save">Enregistrer</button></div>' +
        '<div class="mt-2" id="ipe-msg"></div>');
      $('#ipe-save').on('click', function() {
        var p = { id: d.id };
        $('#ipe-card').find('input,select').each(function() { p[this.name] = $(this).val(); });
        p.port = Number(p.port) || 80;
        p.interval = Number(p.interval) || 15;
        if (p.pass === '') delete p.pass;          // vide : mot de passe inchange
        var $b = $(this).prop('disabled', true);
        A.postJSON('/api/ip/update', p).then(function() { window.location.hash = '#ipDevices'; }, function(xhr) {
          msg('#ipe-msg', 'danger', errMsg(xhr, 'Modification impossible'));
        }).always(function() { $b.prop('disabled', false); });
      });
    }).fail(function(xhr) { $('#ipe-card').html('<div class="alert alert-danger mb-0">' + errMsg(xhr, 'Erreur de chargement') + '</div>'); });
  }

  // ==========================================================================
  // PAGE : configuration du module
  // ==========================================================================
  function pageConfig() {
    A.setContent(layout('config', 'Config appareils IP',
      '<div class="card p-3 mb-3" style="max-width:720px;">' +
        '<div class="form-check form-switch mb-2"><input class="form-check-input" type="checkbox" id="ipc-enabled">' +
          '<label class="form-check-label" for="ipc-enabled">Module Appareils IP actif</label></div>' +
        '<p class="text-muted small mb-0">Prises, relais et compteurs WiFi/Ethernet pilotés par leur API HTTP locale (Shelly, Tasmota, go-e). ' +
          'Leurs mesures et leurs actions apparaissent dans <a href="#devices">Appareils</a>, les règles et les groupes d\'actions.</p>' +
        '<div class="mt-2" id="ipc-msg"></div>' +
      '</div>' +
      '<div class="card p-3" style="max-width:720px;"><h6>Aller plus loin</h6><ul class="small mb-0">' +
        '<li>Appareil non reconnu : <a href="#ipModel">créer un modèle</a> à partir de son API.</li>' +
        '<li>Freebox : <a href="#freebox">connexion, WiFi, présence des téléphones</a> (paquet Freebox).</li>' +
        '<li>Services Internet (Météo…) : paquets de <a href="#configModules">Config &gt; Modules</a>.</li>' +
      '</ul></div>'));
    $.getJSON('/api/ip/devices').then(function(d) { $('#ipc-enabled').prop('checked', !!d.enabled); });
    $('#ipc-enabled').on('change', function() {
      var on = this.checked;
      A.postJSON('/api/ip/enable', { enabled: on }).then(function() {
        msg('#ipc-msg', 'success', on ? 'Module actif.' : 'Module arrêté : les appareils ne sont plus relevés.');
      }, function(xhr) { msg('#ipc-msg', 'danger', errMsg(xhr, 'Changement impossible')); });
    });
  }

  A.registerPage('ipDevices', pageDevices);
  A.registerPage('ipAdd', pageAdd);
  A.registerPage('ipEdit', pageEdit);
  A.registerPage('ipConfig', pageConfig);
})();
