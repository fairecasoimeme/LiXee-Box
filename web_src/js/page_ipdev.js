// ============================================================================
// LiXee-Box - Appareils IP, meme dessin que les pages LoRa et Zigbee
//   #ipDevices         fiches des appareils (etat, mesures en direct, actions)
//   #ipAdd             ajout : recherche sur le reseau, ou adresse + detection
//   #ipEdit?id=        modification (adresse, modele, identifiants, releve)
//   #ipConfig          module actif, modeles personnels, Freebox, paquets
// La page "Creer un modele" (#ipModel, page_ipmodel.js) prend le meme menu
// (A.ipLayoutOpen / A.ipLayoutClose).
// Les mesures et les actions apparaissent aussi dans Appareils, les regles et
// les groupes d'actions. API : /api/ip/* (components/webserver/web_ipdev.cpp),
// mesures et actions des fiches : /api/zigbee/cards et /api/zigbee/values
// (appareils IP compris), barre d'actions de page_zigbee.js (A.zbCard).
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  var SPINNER = '<div class="text-center p-3"><div class="spinner-border" role="status"></div></div>';

  // Icones : celles de la page Zigbee (Bootstrap Icons / Feather, A.zbCard.ico),
  // loupe de la recherche de app.js ; icone d'appareil comme la page Appareils
  function zi(name) { return (A.zbCard && A.zbCard.ico && A.zbCard.ico[name]) || ''; }
  var ICON_SEARCH = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" style="width:16px;" viewBox="0 0 16 16"><path d="M11.742 10.344a6.5 6.5 0 1 0-1.397 1.398h-.001c.03.04.062.078.098.115l3.85 3.85a1 1 0 0 0 1.415-1.414l-3.85-3.85a1.007 1.007 0 0 0-.115-.1zM12 6.5a5.5 5.5 0 1 1-11 0 5.5 5.5 0 0 1 11 0z"/></svg>';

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

  // Icone de l'ancienne entree de menu Freebox (carte Freebox de la page Config)
  var FBX_ICON = '<svg style="width:16px;" xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" class="bi bi-router" viewBox="0 0 16 16"><path d="M5.525 3.025a3.5 3.5 0 0 1 4.95 0 .5.5 0 1 0 .707-.707 4.5 4.5 0 0 0-6.364 0 .5.5 0 0 0 .707.707"/><path d="M6.94 4.44a1.5 1.5 0 0 1 2.12 0 .5.5 0 0 0 .708-.708 2.5 2.5 0 0 0-3.536 0 .5.5 0 0 0 .707.707ZM2.5 11a.5.5 0 1 1 0-1 .5.5 0 0 1 0 1m4.5-.5a.5.5 0 1 0 1 0 .5.5 0 0 0-1 0m2.5.5a.5.5 0 1 1 0-1 .5.5 0 0 1 0 1m1.5-.5a.5.5 0 1 0 1 0 .5.5 0 0 0-1 0m2 0a.5.5 0 1 0 1 0 .5.5 0 0 0-1 0"/><path d="M2.974 2.342a.5.5 0 1 0-.948.316L3.806 8H1.5A1.5 1.5 0 0 0 0 9.5v2A1.5 1.5 0 0 0 1.5 13H2a.5.5 0 0 0 .5.5h2A.5.5 0 0 0 5 13h6a.5.5 0 0 0 .5.5h2a.5.5 0 0 0 .5-.5h.5a1.5 1.5 0 0 0 1.5-1.5v-2A1.5 1.5 0 0 0 14.5 8h-2.306l1.78-5.342a.5.5 0 1 0-.948-.316L11.14 8H4.86zM14.5 9a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-.5.5h-13a.5.5 0 0 1-.5-.5v-2a.5.5 0 0 1 .5-.5z"/></svg>';
  // Menu lateral Appareils / Config / Modeles (comme LoRa)
  function layoutOpen(active) {
    function btn(hash, icon, label, key) {
      return '<a href="#' + hash + '" style="width:100px;height:64px;" class="btn btn-primary mb-1' +
        (active === key ? ' disabled' : '') + '">' + icon + '<br> ' + label + '</a>&nbsp;';
    }
    // Icones de la page Zigbee : taille fixee comme sur ses cartes (.zbc-btns)
    return '<style>.ipd-lay .btn svg{width:16px;height:16px;flex-shrink:0}</style>' +
      '<div class="row p-4 justify-content-md-center ipd-lay">' +
      '<div class="col-sm-2"><div class="btn-group-horizontal">' +
        btn('ipDevices', zi('devices'), 'Appareils', 'devices') +
        btn('ipConfig', zi('config'), 'Config', 'config') +
        btn('ipModel', zi('card'), 'Modèles', 'models') +
      '</div></div><div class="col-sm-10">';
  }
  var LAYOUT_CLOSE = '</div></div>';
  function layout(active, title, inner) { return layoutOpen(active) + '<h4>' + title + '</h4>' + inner + LAYOUT_CLOSE; }
  A.ipLayoutOpen = layoutOpen;
  A.ipLayoutClose = LAYOUT_CLOSE;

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
    var zb = A.zbCard || {};
    // Sans image : retiree (pas de place vide devant le nom)
    return zb.devIcon ? '<span class="ipd-ico">' + zb.devIcon({ model: d.model, deviceId: 0, ip: true, icon: d.icon })
      .replace('window._zbImgErr(this)', 'window._ipdImgErr(this)') + '</span>' : '';
  }
  window._ipdImgErr = function(img) {
    var alt = img.getAttribute('data-alt');
    if (alt) { img.removeAttribute('data-alt'); img.src = alt; return; }
    img.onerror = null;
    img.outerHTML = window.LixeeIpIcon ? window.LixeeIpIcon(48) : '';
  };

  function stateBadge(d) {
    if (!d.polls) return '<span class="badge bg-secondary">en attente</span>';
    if (d.online) return '<span class="badge bg-success">en ligne</span>';
    return '<span class="badge bg-danger" title="' + esc(d.lastError || '') + '">injoignable</span>';
  }

  // Identifiant DOM d'une valeur (cle "0B04_1291" de /api/zigbee/cards)
  function vid(ieee, k) { return 'ipd-v-' + String(ieee).toUpperCase() + '-' + k; }

  // ==========================================================================
  // PAGE : fiches des appareils
  // ==========================================================================
  var openDetails = {};
  var devices = [];
  var sig = '';           // dessin des fiches : refait seulement si la liste change
  var since = 0;          // /api/zigbee/values : changements depuis
  var haOn = false;       // MQTT Home Assistant actif : bouton Discover

  function pageDevices() {
    sig = '';
    var zb = A.zbCard || {};
    A.setContent((zb.css || '') + '<style>.ipd-ico img{height:48px;width:48px;object-fit:contain;margin-right:8px}' +
      '.ipd-ico svg{width:48px;height:48px;margin-right:8px;vertical-align:middle}</style>' +
      layout('devices', 'Config appareils IP',
      '<div class="d-flex justify-content-end">' +
        '<a class="btn btn-primary mb-1" href="#ipAdd" style="width:120px;height:64px;">' + zi('plus') + '<br> Ajouter</a>' +
      '</div><div id="ipd-msg" class="my-2"></div><div id="ipd-body">' + SPINNER + '</div>'));
    $.getJSON('/api/config/mqtt').done(function(c) { haOn = !!(c && c.enableMqtt && c.HAMQTT); })
      .always(function() { loadModels().always(load); });
    A.pageInterval(load, 10000);
    A.pageInterval(loadValues, 5000);
    if (zb.bindActions) zb.bindActions($('#page-content'));

    var $b = $('#ipd-body');
    $b.on('click', '.ipd-poll', function() {
      var id = $(this).attr('data-id');
      A.postJSON('/api/ip/poll', { id: id }).then(function() { setTimeout(function() { load(); loadValues(); }, 1500); });
    });
    $b.on('click', '.ipd-disc', function() {
      var $x = $(this).prop('disabled', true);
      A.postJSON('/api/zigbee/discover', { ieee: $x.attr('data-id') }).then(function(r) {
        A.showAlert(esc((r && r.message) || 'Publié'), 'success');
      }, function(xhr) { A.showAlert(errMsg(xhr, 'Publication impossible'), 'danger'); })
        .always(function() { $x.prop('disabled', false); });
    });
    $b.on('click', '.ipd-del', function() {
      var id = $(this).attr('data-id');
      var d = devices.filter(function(x) { return x.id === id; })[0] || {};
      var extra = isService(d) ? '\nCe service revient si son paquet est réinstallé (Système > Modules).' : '';
      if (!confirm('Supprimer l\'appareil « ' + (d.alias || d.label || id) + ' » ?\nSa fiche et ses valeurs sont aussi effacées.' + extra)) return;
      A.postJSON('/api/ip/delete', { id: id, removeData: true }).then(function() { sig = ''; load(); }, function(xhr) {
        msg('#ipd-msg', 'danger', errMsg(xhr, 'Suppression impossible'));
      });
    });
  }

  function load() {
    $.when($.getJSON('/api/ip/devices'), $.getJSON('/api/zigbee/cards')).done(function(a, b) {
      if (b[0] && b[0].now) since = b[0].now;
      render(a[0] || {}, (b[0] && b[0].devices) || []);
    }).fail(function(xhr) {
      $('#ipd-body').html('<div class="alert alert-danger">' + errMsg(xhr, 'Erreur de chargement') + '</div>');
    });
  }

  // Valeurs en direct, sans redessiner les fiches (comme la page Appareils)
  function loadValues() {
    if (!$('#ipd-body .card').length) return;
    var zb = A.zbCard || {};
    $.getJSON('/api/zigbee/values?since=' + since).done(function(r) {
      since = r.now || since;
      $.each(r.devices || {}, function(ieee, d) {
        $.each(d.v || {}, function(k, v) {
          var el = document.getElementById(vid(ieee, k));
          if (!el) return;
          if (zb.setText) zb.setText(el, v === '' ? '-' : v); else el.textContent = v === '' ? '-' : v;
        });
        if (zb.syncCovers) zb.syncCovers(ieee, d.cover, d.level);
      });
    });
  }

  function row(label, value, style, id) {
    // Libelle coupe seulement entre deux mots ; valeur longue coupee ou il
    // faut (adresse, modele...) pour rester dans la fiche
    return '<tr><td style="color:#6c757d;font-weight:500;overflow-wrap:normal;padding-right:6px;">' + label + '</td>' +
      '<td' + (id ? ' id="' + id + '"' : '') + ' style="font-family:Courier New,monospace;text-align:right;overflow-wrap:anywhere;' + (style || '') + '">' + value + '</td></tr>';
  }

  function ageStyle(d) { return !d.online || d.age < 0 ? 'color:#c0392b;' : 'color:#27ae60;'; }

  function render(st, cards) {
    var body = $('#ipd-body');
    if (!body.length) return;
    if (!st.enabled) {
      sig = '';
      body.html('<div class="text-center p-4" style="font-size:20px;font-weight:bold;">Module Appareils IP inactif</div>' +
        '<p class="text-center"><a href="#ipConfig">L\'activer dans Config</a></p>');
      return;
    }
    devices = st.devices || [];
    if (!devices.length) {
      sig = '';
      body.html('<div class="text-center p-4" style="font-size:22px;font-weight:bold;">Aucun appareil IP</div>' +
        '<p class="text-center"><a href="#ipAdd">Ajouter un appareil</a></p>');
      return;
    }
    var byId = {};
    cards.forEach(function(c) { if (c.ip) byId[String(c.ieee).toUpperCase()] = c; });

    var s = haOn + '|' + devices.map(function(d) {
      var c = byId[String(d.id).toUpperCase()] || {};
      return [d.id, d.model, d.alias, d.ip, d.port, d.interval, (c.states || []).length, (c.actions || []).length].join(',');
    }).join(';');
    if (s === sig) {
      // Meme liste : etat et age seulement (les valeurs suivent loadValues)
      devices.forEach(function(d) {
        var id = String(d.id).toUpperCase();
        $('#ipd-age-' + id).text(fmtAge(d.age)).attr('style', 'font-family:Courier New,monospace;text-align:right;' + ageStyle(d));
        $('#ipd-st-' + id).html(stateBadge(d));
        $('#ipd-err-' + id).text(d.lastError && !d.online ? d.lastError : '');
      });
      return;
    }
    sig = s;
    body.find('details[data-id]').each(function() { openDetails[$(this).attr('data-id')] = this.open; });

    var zb = A.zbCard || {};
    var html = '<h5>Liste des appareils</h5><div class="row g-4" style="font-size:12px;">';
    devices.forEach(function(d) {
      var m = modelOf(d.model) || {}, svc = !!m.service, fiche = '#device?ieee=' + encodeURIComponent(d.id);
      var id = String(d.id).toUpperCase();
      html += '<div class="col-12 col-sm-6 col-md-4 col-lg-3"><div class="card h-100 border-0 shadow-sm" style="border-radius:12px;">' +
        '<div class="card-header bg-white border-0 text-break" style="font-weight:600;font-size:14px;">' +
          '<a href="' + fiche + '" style="color:#222;text-decoration:none;">' + cardIcon(d) + esc(d.alias || d.label) + '</a>' +
        // Corps en colonne : barre de boutons poussee en bas, alignee d'une fiche a l'autre
        '</div><div class="card-body d-flex flex-column" style="padding:12px 16px;min-width:0;overflow-wrap:anywhere;"><table style="width:100%;font-size:12px;">' +
        (m.vendor ? row('Fabricant', esc(m.vendor)) : '') +
        row('Mod&egrave;le', esc(d.label || d.model)) +
        (svc ? row('Service', esc(d.ip)) + (m.pkg ? row('Paquet', esc(m.pkg)) : '')
             : row('Adresse', esc(d.ip) + (d.port && d.port !== 80 ? ':' + esc(d.port) : ''))) +
        row('Relev&eacute;', fmtInterval(d.interval)) +
        row('Dernier relev&eacute;', fmtAge(d.age), ageStyle(d), 'ipd-age-' + id) +
        row('&Eacute;tat', stateBadge(d), '', 'ipd-st-' + id) +
        '</table>' +
        '<div class="text-danger mt-1" id="ipd-err-' + id + '">' + (d.lastError && !d.online ? esc(d.lastError) : '') + '</div>' +
        (svc ? '<div class="text-muted mt-1">Réglages du service : <a href="#configModules">Système &gt; Modules</a></div>' : '');

      var c = byId[id], states = (c && c.states) || [];
      if (states.length) {
        html += '<details data-id="' + esc(d.id) + '"' + (openDetails[d.id] ? ' open' : '') + ' style="margin-top:10px;">' +
          '<summary style="cursor:pointer;color:#0f70b7;font-weight:600;">Mesures (' + states.length + ')</summary>' +
          '<table class="table table-sm mb-0" style="font-size:12px;">';
        states.forEach(function(s) {
          html += '<tr><td>' + esc(s.n) + '</td><td style="text-align:right;font-family:Courier New,monospace;">' +
            '<span id="' + vid(id, s.k) + '">' + esc(s.v === '' ? '-' : s.v) + '</span>' + (s.u ? ' ' + esc(s.u) : '') + '</td></tr>';
        });
        html += '</table></details>';
      }
      // Bas de fiche (mt-auto) : commandes de l'appareil (marche / arret,
      // niveau..., comme les cartes Zigbee) puis barre de boutons
      html += '<div class="mt-auto">';
      if (c && (c.actions || []).length && zb.actionsHtml) {
        html += '<div class="zb-actions mt-2" style="padding:8px 0;background:none;border:none;">' + zb.actionsHtml(c) + '</div>';
      }

      html += '<div class="d-flex flex-wrap gap-1 mt-3 pt-3" style="border-top:1px solid #e9ecef;">' +
          '<a href="' + fiche + '" class="btn btn-info btn-sm text-white" title="Fiche appareil">' + zi('card') + '</a>' +
          '<button class="btn btn-warning btn-sm ipd-poll" data-id="' + esc(d.id) + '" title="Relever maintenant">' + zi('refresh') + '</button>' +
          (haOn ? '<button class="btn btn-warning btn-sm ipd-disc" data-id="' + esc(d.id) + '" title="MQTT Discover (Home Assistant)">' + zi('mqtt') + '</button>' : '') +
          (svc ? '' : '<a href="#ipEdit?id=' + encodeURIComponent(d.id) + '" class="btn btn-secondary btn-sm" title="Modifier (adresse, identifiants, relevé)">' + zi('config') + '</a>') +
          '<button class="btn btn-danger btn-sm ipd-del" data-id="' + esc(d.id) + '" title="Supprimer">' + zi('trash') + '</button>' +
        '</div></div>' +
        '</div></div></div>';
    });
    html += '</div>';
    body.html(html);
  }

  // ==========================================================================
  // PAGE : ajout d'un appareil (recherche, ou adresse et detection)
  // ==========================================================================
  var scanTimer = null;

  function pageAdd() {
    if (scanTimer) { clearTimeout(scanTimer); scanTimer = null; }
    A.setContent(layout('add', 'Ajouter un appareil IP',
      '<div class="card p-4 mb-3" style="max-width:720px;">' +
        '<div class="d-flex flex-wrap align-items-center gap-2">' +
          '<h5 class="mb-0 me-auto">Rechercher sur le réseau</h5>' +
          '<button type="button" class="btn btn-primary" id="ipa-scan">' + ICON_SEARCH + ' Rechercher</button>' +
        '</div>' +
        '<div class="form-text">Shelly, Tasmota, go-e… répondant sur le réseau local de la box (une vingtaine de secondes).</div>' +
        '<div class="mt-2" id="ipa-scan-res"></div>' +
      '</div>' +
      '<div class="card p-4" style="max-width:720px;" id="ipa-card">' +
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

    // ---------------------------------------------------------------- recherche
    var found = [];
    function scanHtml(r) {
      var h = '';
      if (r.running) {
        var pct = r.total ? Math.round(100 * r.done / r.total) : 0;
        h += '<div class="small text-muted mb-1">' + (r.phase === 'ports' || r.phase === 'udp' ? 'Recherche des appareils' + (r.net ? ' sur ' + esc(r.net) : '') + '…'
          : 'Identification ' + r.done + ' / ' + r.total + '…') + '</div>' +
          '<div class="progress" style="height:6px;"><div class="progress-bar" style="width:' + pct + '%"></div></div>';
      } else if (r.phase === 'erreur') {
        return '<div class="alert alert-warning py-2 mb-0">Adresse de la box introuvable : réseau non connecté ?</div>';
      }
      found = r.results || [];
      var ok = found.filter(function(x) { return x.ok; });
      var locked = found.filter(function(x) { return !x.ok && /identifiants/i.test(x.error || ''); });
      var other = found.filter(function(x) { return !x.ok && !/identifiants/i.test(x.error || ''); });
      if (!r.running && r.phase === 'fini' && !ok.length && !locked.length) {
        h += '<div class="text-muted small mt-2">Aucun appareil reconnu' + (r.net ? ' sur ' + esc(r.net) : '') + '.</div>';
      }
      if (ok.length || locked.length) {
        h += '<div class="list-group mt-2">';
        ok.forEach(function(x) {
          h += '<div class="list-group-item d-flex align-items-center gap-2"><div class="me-auto"><div class="fw-semibold">' +
            esc(x.name || x.label) + '</div><div class="small text-muted">' + esc(x.label) + ' · ' + esc(x.ip) +
            (x.mac ? ' · ' + esc(x.mac) : '') + '</div></div>' +
            (x.known ? '<span class="badge bg-light text-muted border">déjà ajouté</span>'
                     : '<button type="button" class="btn btn-sm btn-success ipa-pick" data-ip="' + esc(x.ip) + '">Ajouter</button>') + '</div>';
        });
        locked.forEach(function(x) {
          h += '<div class="list-group-item d-flex align-items-center gap-2"><div class="me-auto"><div class="fw-semibold">' +
            esc(x.ip) + '</div><div class="small text-muted">Protégé par mot de passe</div></div>' +
            (x.known ? '<span class="badge bg-light text-muted border">déjà ajouté</span>'
                     : '<button type="button" class="btn btn-sm btn-outline-primary ipa-locked" data-ip="' + esc(x.ip) + '">Identifiants</button>') + '</div>';
        });
        h += '</div>';
      }
      if (other.length) {
        h += '<details class="mt-2 small"><summary class="text-muted">Autres appareils web non reconnus (' + other.length + ')</summary>' +
          '<div class="mt-1">' + other.map(function(x) {
            return '<a href="#" class="ipa-other me-2" data-ip="' + esc(x.ip) + '">' + esc(x.ip) + '</a>';
          }).join('') + '</div><div class="text-muted mt-1">Un de ces appareils est à vous ? Choisissez son modèle, ou <a href="#ipModel">créez-en un</a>.</div></details>';
      }
      return h;
    }
    function pollScan() {
      if (!$('#ipa-scan-res').length) { scanTimer = null; return; }
      $.getJSON('/api/ip/scan').done(function(r) {
        $('#ipa-scan-res').html(scanHtml(r));
        $('#ipa-scan').prop('disabled', !!r.running);
        if (r.running) scanTimer = setTimeout(pollScan, 1000);
        else scanTimer = null;
      }).fail(function() { scanTimer = null; $('#ipa-scan').prop('disabled', false); });
    }
    // Recherche en cours ou deja faite : resultats affiches a l'ouverture
    $.getJSON('/api/ip/scan').done(function(r) {
      if (r.running) pollScan();
      else if ((r.results || []).length) $('#ipa-scan-res').html(scanHtml(r));
    });
    $('#ipa-scan').on('click', function() {
      $(this).prop('disabled', true);
      $('#ipa-scan-res').html('<div class="small text-muted">Démarrage…</div>');
      A.postJSON('/api/ip/scan', {}).then(function() { setTimeout(pollScan, 800); }, function(xhr) {
        $('#ipa-scan').prop('disabled', false);
        $('#ipa-scan-res').html('<div class="alert alert-warning py-2 mb-0">' + errMsg(xhr, 'Recherche impossible') + '</div>');
      });
    });
    function fillIp(ip) {
      $('#ipa-ip').val(ip);
      $('#ipa-port').val(80);
      $('#ipa-card')[0].scrollIntoView({ behavior: 'smooth', block: 'start' });
    }
    $('#ipa-scan-res').on('click', '.ipa-pick', function() {
      var ip = $(this).attr('data-ip');
      var x = found.filter(function(f) { return f.ip === ip; })[0] || {};
      fillIp(ip);
      step2();
      $('#ipa-model').val(x.model || '');
      $('#ipa-alias').val(x.name || '');
      msg('#ipa-probe-msg', 'success', '<b>' + esc(x.label || '') + '</b>' + (x.name ? ' « ' + esc(x.name) + ' »' : '') +
        (x.mac ? ' · MAC ' + esc(x.mac) : '') + ' · trouvé par la recherche');
    });
    $('#ipa-scan-res').on('click', '.ipa-locked', function() {
      fillIp($(this).attr('data-ip'));
      msg('#ipa-probe-msg', 'info', 'Appareil protégé : saisissez son utilisateur et son mot de passe, puis « Détecter ».');
      $('#ipa-user').trigger('focus');
    });
    $('#ipa-scan-res').on('click', '.ipa-other', function(e) {
      e.preventDefault();
      fillIp($(this).attr('data-ip'));
      step2();
    });

    // ---------------------------------------------------------------- adresse et detection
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
        '<div class="mt-3 text-end"><a class="btn btn-outline-secondary" href="#ipDevices">Annuler</a> <button type="button" class="btn btn-primary" id="ipe-save">Enregistrer</button></div>' +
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
          'Leurs mesures et leurs actions apparaissent dans <a href="#devices">Appareils › Synthèse</a>, les règles et les groupes d\'actions.</p>' +
        '<div class="mt-2" id="ipc-msg"></div>' +
      '</div>' +
      // Freebox : appareil IP a part (pilote dedie), reglee depuis cette page
      '<div class="card p-3 mb-3" style="max-width:720px;">' +
        '<div class="d-flex flex-wrap align-items-center gap-2">' +
          '<h6 class="mb-0 d-flex align-items-center gap-2">' + FBX_ICON + 'Freebox</h6>' +
          '<a class="btn btn-sm btn-outline-dark ms-auto" href="#freebox">Configurer</a>' +
        '</div>' +
        '<p class="text-muted small mb-0 mt-2">Connexion à la Freebox, WiFi et présence des téléphones. ' +
          'Nécessite le paquet Freebox (<a href="#configModules">Système &gt; Modules</a>).</p>' +
      '</div>' +
      '<div class="card p-3" style="max-width:720px;"><h6>Aller plus loin</h6><ul class="small mb-0">' +
        '<li>Appareil non reconnu : <a href="#ipModel">créer un modèle</a> à partir de son API.</li>' +
        '<li>Services Internet (Météo…) : paquets de <a href="#configModules">Système &gt; Modules</a>.</li>' +
      '</ul></div>'));
    $.getJSON('/api/ip/devices').then(function(d) { $('#ipc-enabled').prop('checked', !!d.enabled); });
    $('#ipc-enabled').on('change', function() {
      var on = this.checked;
      A.postJSON('/api/modules', { module: 'ip', on: on }).then(function() {
        A.refreshModules();
        msg('#ipc-msg', 'success', on ? 'Module actif.' : 'Module arrêté : les appareils ne sont plus relevés.');
      }, function(xhr) { msg('#ipc-msg', 'danger', errMsg(xhr, 'Changement impossible')); });
    });
  }

  A.registerPage('ipDevices', pageDevices);
  A.registerPage('ipAdd', pageAdd);
  A.registerPage('ipEdit', pageEdit);
  A.registerPage('ipConfig', pageConfig);
})();
