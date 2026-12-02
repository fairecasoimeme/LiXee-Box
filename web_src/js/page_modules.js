// ============================================================================
// Page Système > Modules (#configModules) : materiel detecte et modules
// optionnels actives ou non. API : /api/modules (components/webserver/web_modules.cpp).
//
// Un module inactif ne demarre ni tache ni connexion et ses menus sont masques
// (app.js, data-mod). Les interrupteurs sont les memes que ceux des pages des
// modules. Les icones sont celles du menu (copiees de la barre de navigation).
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  // Icone Ethernet (absente du menu)
  var ETH_SVG = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" viewBox="0 0 16 16">' +
    '<path d="M14 13.5v-7a.5.5 0 0 0-.5-.5H12V4.5a.5.5 0 0 0-.5-.5h-1v-.5A.5.5 0 0 0 10 3H6a.5.5 0 0 0-.5.5V4h-1a.5.5 0 0 0-.5.5V6H2.5a.5.5 0 0 0-.5.5v7a.5.5 0 0 0 .5.5h11a.5.5 0 0 0 .5-.5M3.75 11h.5a.25.25 0 0 1 .25.25v1.5a.25.25 0 0 1-.25.25h-.5a.25.25 0 0 1-.25-.25v-1.5a.25.25 0 0 1 .25-.25m2 0h.5a.25.25 0 0 1 .25.25v1.5a.25.25 0 0 1-.25.25h-.5a.25.25 0 0 1-.25-.25v-1.5a.25.25 0 0 1 .25-.25m1.75.25a.25.25 0 0 1 .25-.25h.5a.25.25 0 0 1 .25.25v1.5a.25.25 0 0 1-.25.25h-.5a.25.25 0 0 1-.25-.25zM9.75 11h.5a.25.25 0 0 1 .25.25v1.5a.25.25 0 0 1-.25.25h-.5a.25.25 0 0 1-.25-.25v-1.5a.25.25 0 0 1 .25-.25m1.75.25a.25.25 0 0 1 .25-.25h.5a.25.25 0 0 1 .25.25v1.5a.25.25 0 0 1-.25.25h-.5a.25.25 0 0 1-.25-.25z"/>' +
    '<path d="M0 2a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2H2a2 2 0 0 1-2-2zm1 0v12a1 1 0 0 0 1 1h12a1 1 0 0 0 1-1V2a1 1 0 0 0-1-1H2a1 1 0 0 0-1 1"/></svg>';

  var HW = [
    { k: 'zigbee',   name: 'Zigbee (ZiGate)', icon: '#zigbee',     yes: 'Clé radio détectée au démarrage', no: 'Clé radio non détectée : menus Zigbee masqués' },
    { k: 'lora',     name: 'LoRa',            icon: '#configLora', yes: 'Module radio détecté',            no: 'Absent sur cette carte : menus masqués' },
    { k: 'ethernet', name: 'Ethernet',        svg: ETH_SVG,        yes: 'Câble réseau (LiXee-Box Pro)',    no: 'Absent sur cette carte' }
  ];

  var MODS = [
    { k: 'matter', name: 'Matter',             icon: '#matter',     page: '#matter',      desc: 'Apple Maison, Google Home, Alexa, Home Assistant' },
    { k: 'ip',     name: 'Appareils IP',       icon: '#ipDevices',  page: '#ipDevices',   desc: 'Shelly, Tasmota, go-e et modèles personnels' },
    { k: 'mcp',    name: 'Assistants IA',      icon: '#configMcp',  page: '#configMcp',   desc: 'Claude, ChatGPT, Mistral (serveur MCP)' },
    { k: 'mqtt',   name: 'MQTT',               icon: '#mqtt',       page: '#mqtt',        desc: 'Envoi vers un broker (Home Assistant, Jeedom…)' },
    { k: 'push',   name: 'WebPush', icon: '#webpush',    page: '#webpush',     desc: 'Alertes sur le téléphone (Web Push)' },
    { k: 'ocpp',   name: 'Bornes OCPP',        icon: '#ocpp',       page: '#ocpp',        desc: 'Bornes de recharge OCPP 1.6J (serveur local)', beta: true, need: 'Nécessite le module Appareils IP' },
    { k: 'router', name: 'Routeur solaire',    icon: '#router',     page: '#router',      desc: 'Prises et relais allumés sur le surplus solaire', beta: true }
  ];

  var last = null;
  var busy = false;

  /** Icone d'une entree du menu (meme dessin partout), a la taille de la page. */
  function iconOf(item) {
    var html = item.svg || '';
    if (item.icon) {
      var svg = document.querySelector('.navbar a.dropdown-item[href="' + item.icon + '"] svg');
      if (svg) html = svg.outerHTML;
    }
    return '<span class="mod-ic">' + html + '</span>';
  }

  function kb(n) { return n >= 1048576 ? (Math.round(n / 104857.6) / 10).toLocaleString('fr-FR') + ' Mo' : Math.round(n / 1024) + ' Ko'; }

  function badge(cls, txt) { return '<span class="badge ' + cls + '">' + txt + '</span>'; }

  function modState(m, s) {
    if (m.k === 'matter' && s.reboot) return badge('bg-warning text-dark', 'Au redémarrage');
    if ((m.k === 'fbx' || m.k === 'ocpp') && !s.avail) return badge('bg-light text-muted border', 'Indisponible');
    if (!s.on) return badge('bg-light text-muted border', 'Inactif');
    if (m.k === 'mqtt' && !s.setup) return badge('bg-warning text-dark', 'Serveur à régler');
    if (m.k === 'mqtt' && !s.connected) return badge('bg-warning text-dark', 'Non connecté');
    return badge('bg-success', 'Actif');
  }

  function modNote(m, s) {
    if (m.k === 'fbx' || m.k === 'ocpp') return s.avail ? '' : m.need;
    if (m.k === 'ip' && s.on && s.devices) return s.devices + ' appareil' + (s.devices > 1 ? 's' : '');
    if (m.k === 'push' && !s.setup) return 'Adresse du serveur à régler d\'abord';
    return '';
  }

  function render() {
    var d = last;
    if (!d) return;
    var on = 0;
    MODS.forEach(function(m) { if ((d.modules[m.k] || {}).on) on++; });
    $('#mods-ram').text(kb(d.internalFree));
    $('#mods-psram').text(kb(d.psramFree));
    $('#mods-count').text(on + ' / ' + MODS.length);

    var h = '';
    HW.forEach(function(x) {
      var yes = !!d.hardware[x.k];
      var txt = esc(yes ? x.yes : x.no), cls = 'text-muted';
      var b = yes ? badge('bg-success', 'Détecté') : badge('bg-light text-muted border', 'Absent');
      // Clé Zigbee muette (#125) : detectee, puis plus aucune reponse
      if (x.k === 'zigbee' && d.hardware.zigbeeMute) {
        var mn = Math.max(1, Math.round((d.hardware.zigbeeMuteFor || 0) / 60));
        txt = 'Clé radio muette depuis ' + mn + ' min : ' + (d.hardware.zigbeeCanReset ?
          'redémarrage de la clé' + (d.hardware.zigbeeResets ? ' (essai ' + d.hardware.zigbeeResets + ')' : '') :
          'débranchez puis rebranchez la box');
        cls = 'text-warning-emphasis';
        b = badge('bg-warning text-dark', 'Muette');
      }
      h += '<li class="list-group-item d-flex align-items-center gap-3">' + iconOf(x) +
        '<div class="flex-grow-1"><div class="fw-semibold">' + esc(x.name) + '</div>' +
        '<div class="small ' + cls + '">' + txt + '</div></div>' + b + '</li>';
    });
    $('#mods-hw').html(h);

    h = '';
    MODS.forEach(function(m) {
      var s = d.modules[m.k];
      if (!s) return;
      var note = modNote(m, s);
      var dis = (m.k === 'fbx' || m.k === 'ocpp') && !s.avail;
      h += '<li class="list-group-item d-flex flex-wrap align-items-center gap-3" data-k="' + m.k + '">' + iconOf(m) +
        '<div style="flex:1 1 220px;min-width:0"><div class="fw-semibold">' + esc(m.name) +
          (m.beta ? ' <span class="badge bg-info text-dark fw-normal">Bêta</span>' : '') + '</div>' +
        '<div class="small text-muted">' + esc(m.desc) + (note ? ' · <span class="text-body">' + esc(note) + '</span>' : '') + '</div></div>' +
        modState(m, s) +
        '<a class="small text-nowrap" href="' + m.page + '">Régler</a>' +
        '<div class="form-check form-switch m-0"><input class="form-check-input mod-sw" type="checkbox" role="switch" aria-label="' +
          esc(m.name) + '"' + (s.on ? ' checked' : '') + (dis || busy ? ' disabled' : '') + '></div></li>';
    });
    $('#mods-list').html(h);
    $('#mods-reboot').toggle(!!(d.modules.matter && d.modules.matter.reboot));
  }

  function load() {
    return $.ajax({ url: '/api/modules', dataType: 'json', cache: false }).done(function(d) {
      last = d;
      render();
    }).fail(function(x) {
      $('#mods-list').html('<li class="list-group-item text-danger">' + A.apiErrorMsg(x, 'Lecture impossible') + '</li>');
    });
  }

  function toggle(k, on) {
    busy = true;
    render();
    A.postJSON('/api/modules', { module: k, on: on }).done(function(d) {
      last = d;
      A.showAlert(esc(d.message || 'Enregistré'));
      if (A.refreshModules) A.refreshModules();          // menus affiches ou masques
    }).fail(function(x) {
      A.showAlert(A.apiErrorMsg(x, 'Enregistrement impossible'), 'danger');
    }).always(function() {
      busy = false;
      render();
    });
  }

  function pageConfigModules() {
    last = null;
    A.setContent(
      '<style>.mod-ic{width:38px;height:38px;flex:none;display:flex;align-items:center;justify-content:center;' +
        'border-radius:8px;background:var(--bs-tertiary-bg,#f1f3f5);color:var(--bs-secondary-color,#6c757d)}' +
        '.mod-ic svg{width:22px!important;height:22px!important}</style>' +
      '<div class="container py-4">' +
        '<h4 class="mb-2">Modules</h4>' +
        '<p class="text-muted small mb-4">Activez seulement ce dont vous avez besoin : un module inactif ne démarre rien, ' +
          'n\'occupe pas de mémoire et ses menus sont masqués. Ses réglages et ses appareils sont conservés.</p>' +

        '<div class="row g-3 mb-3">' +
          '<div class="col-6 col-md-4"><div class="p-3 rounded bg-body-tertiary"><div class="small text-muted">Mémoire interne libre</div>' +
            '<div class="fs-4" id="mods-ram">…</div></div></div>' +
          '<div class="col-6 col-md-4"><div class="p-3 rounded bg-body-tertiary"><div class="small text-muted">PSRAM libre</div>' +
            '<div class="fs-4" id="mods-psram">…</div></div></div>' +
          '<div class="col-6 col-md-4"><div class="p-3 rounded bg-body-tertiary"><div class="small text-muted">Modules actifs</div>' +
            '<div class="fs-4" id="mods-count">…</div></div></div>' +
        '</div>' +

        '<div class="card shadow-sm mb-3"><div class="card-body pb-1">' +
          '<h5 class="card-title mb-0">Matériel détecté <small class="text-muted fw-normal">automatique</small></h5></div>' +
          '<ul class="list-group list-group-flush" id="mods-hw"></ul></div>' +

        '<div class="card shadow-sm mb-3"><div class="card-body pb-1">' +
          '<h5 class="card-title mb-0">Modules optionnels</h5></div>' +
          '<ul class="list-group list-group-flush" id="mods-list"><li class="list-group-item text-center">' +
            '<div class="spinner-border spinner-border-sm"></div></li></ul>' +
          '<div class="card-body pt-2" id="mods-reboot" style="display:none"><div class="alert alert-warning d-flex align-items-center gap-2 mb-0 py-2">' +
            '<span class="flex-grow-1">Matter s\'appliquera au prochain redémarrage.</span>' +
            '<button type="button" class="btn btn-sm btn-warning" id="mods-reboot-btn">Redémarrer</button></div></div>' +
        '</div>' +

        '<div class="card shadow-sm mb-3"><div class="card-body pb-1">' +
          '<div class="d-flex flex-wrap align-items-center gap-2 mb-2">' +
            '<h5 class="card-title mb-0 flex-grow-1">Paquets</h5>' +
            '<span class="small text-muted" id="pk-cat"></span>' +
            '<button type="button" class="btn btn-sm btn-outline-secondary" id="pk-refresh" title="Relire le catalogue">&#x21bb;</button>' +
          '</div>' +
          '<div class="d-flex flex-wrap gap-1 mb-2" id="pk-filters"></div>' +
          '<div id="pk-note"></div></div>' +
          '<ul class="list-group list-group-flush" id="pk-list"><li class="list-group-item text-center">' +
            '<div class="spinner-border spinner-border-sm"></div></li></ul>' +
          '<input type="file" id="pk-file" accept=".json,application/json" class="d-none">' +
        '</div>' +
        PKG_MODAL +
      '</div>');

    $('#mods-list').on('change', '.mod-sw', function() {
      toggle($(this).closest('[data-k]').attr('data-k'), this.checked);
    });
    $('#mods-reboot-btn').on('click', function() {
      if (!window.confirm('Redémarrer la box maintenant ?')) return;
      $(this).prop('disabled', true);
      $.post('/api/system/reboot', function() { A.showAlert('Redémarrage en cours...'); });
    });
    load();
    pkInit();
  }

  // ==========================================================================
  // Paquets (niveau 2) : catalogue LiXee signe, paquets livres, fichiers.
  // API : /api/packages (components/webserver/web_packages.cpp).
  // ==========================================================================
  function ico(path) {
    return '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" viewBox="0 0 16 16">' + path + '</svg>';
  }
  var PKG_ICONS = {
    cloud: ico('<path d="M4.406 3.342A5.53 5.53 0 0 1 8 2c2.69 0 4.923 2 5.166 4.579C14.758 6.804 16 8.137 16 9.773 16 11.569 14.502 13 12.687 13H3.781C1.708 13 0 11.366 0 9.318c0-1.763 1.266-3.223 2.942-3.593.143-.863.698-1.723 1.464-2.383m.653.757c-.757.653-1.153 1.44-1.153 2.056v.448l-.445.049C2.064 6.805 1 7.952 1 9.318 1 10.785 2.23 12 3.781 12h8.906C13.98 12 15 10.988 15 9.773c0-1.216-1.02-2.228-2.313-2.228h-.5v-.5C12.188 4.825 10.328 3 8 3a4.53 4.53 0 0 0-2.941 1.1z"/>'),
    router: ico('<path d="M5.525 3.025a3.5 3.5 0 0 1 4.95 0 .5.5 0 1 0 .707-.707 4.5 4.5 0 0 0-6.364 0 .5.5 0 0 0 .707.707"/><path d="M2.974 2.342a.5.5 0 1 0-.948.316L3.806 8H1.5A1.5 1.5 0 0 0 0 9.5v2A1.5 1.5 0 0 0 1.5 13H2a.5.5 0 0 0 .5.5h2A.5.5 0 0 0 5 13h6a.5.5 0 0 0 .5.5h2a.5.5 0 0 0 .5-.5h.5a1.5 1.5 0 0 0 1.5-1.5v-2A1.5 1.5 0 0 0 14.5 8h-2.306l1.78-5.342a.5.5 0 1 0-.948-.316L11.14 8H4.86zM14.5 9a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-.5.5h-13a.5.5 0 0 1-.5-.5v-2a.5.5 0 0 1 .5-.5z"/>'),
    bolt: ico('<path d="M5.52.359A.5.5 0 0 1 6 0h4a.5.5 0 0 1 .474.658L8.694 6H12.5a.5.5 0 0 1 .395.807l-7 9a.5.5 0 0 1-.873-.454L6.823 9.5H3.5a.5.5 0 0 1-.48-.641zM6.374 1 4.168 8.5H7.5a.5.5 0 0 1 .478.647L6.78 13.04 11.478 7H8a.5.5 0 0 1-.474-.658L9.306 1z"/>'),
    sun: ico('<path d="M8 11a3 3 0 1 1 0-6 3 3 0 0 1 0 6m0 1a4 4 0 1 0 0-8 4 4 0 0 0 0 8M8 0a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-1 0v-2A.5.5 0 0 1 8 0m0 13a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-1 0v-2A.5.5 0 0 1 8 13m8-5a.5.5 0 0 1-.5.5h-2a.5.5 0 0 1 0-1h2a.5.5 0 0 1 .5.5M3 8a.5.5 0 0 1-.5.5h-2a.5.5 0 0 1 0-1h2A.5.5 0 0 1 3 8"/>'),
    plug: ico('<path d="M6 0a.5.5 0 0 1 .5.5V3h3V.5a.5.5 0 0 1 1 0V3h1a.5.5 0 0 1 .5.5v3A3.5 3.5 0 0 1 8.5 10c-.002.434-.01.845-.04 1.22-.041.514-.126 1.003-.317 1.424a2.08 2.08 0 0 1-.97 1.028C6.725 13.9 6.169 14 5.5 14c-.998 0-1.61.33-1.974.718A1.92 1.92 0 0 0 3 16H2c0-.616.232-1.367.797-1.968C3.374 13.42 4.261 13 5.5 13c.581 0 .962-.088 1.218-.219.241-.123.4-.3.514-.55.121-.266.193-.621.23-1.09.027-.34.035-.718.037-1.141A3.5 3.5 0 0 1 4 6.5v-3a.5.5 0 0 1 .5-.5h1V.5A.5.5 0 0 1 6 0M5 4v2.5A2.5 2.5 0 0 0 7.5 9h1A2.5 2.5 0 0 0 11 6.5V4z"/>'),
    box: ico('<path d="M8.186 1.113a.5.5 0 0 0-.372 0L1.846 3.5 8 5.961 14.154 3.5zM15 4.239l-6.5 2.6v7.922l6.5-2.6V4.24zM7.5 14.762V6.838L1 4.239v7.923zM7.443.184a1.5 1.5 0 0 1 1.114 0l7.129 2.852A.5.5 0 0 1 16 3.5v8.662a1 1 0 0 1-.629.928l-7.185 2.874a.5.5 0 0 1-.372 0L.63 13.09a1 1 0 0 1-.63-.928V3.5a.5.5 0 0 1 .314-.464z"/>')
  };
  var PK_CATS = [['all', 'Tous'], ['web', 'Services web'], ['box', 'Box et réseau'], ['device', 'Appareils'], ['installed', 'Installés']];
  var PKG_MODAL =
    '<div class="modal fade" id="pk-modal" tabindex="-1"><div class="modal-dialog modal-dialog-centered"><div class="modal-content">' +
      '<div class="modal-header"><div class="d-flex align-items-center gap-3"><span class="mod-ic" id="pk-m-ic"></span>' +
        '<div><h5 class="modal-title mb-0" id="pk-m-title"></h5><div class="small" id="pk-m-sub"></div></div></div>' +
        '<button type="button" class="btn-close" data-bs-dismiss="modal" aria-label="Fermer"></button></div>' +
      '<div class="modal-body" id="pk-m-body"></div>' +
      '<div class="modal-footer"><button type="button" class="btn btn-outline-danger me-auto d-none" id="pk-m-del">Désinstaller</button>' +
        '<button type="button" class="btn btn-outline-secondary" data-bs-dismiss="modal">Annuler</button>' +
        '<button type="button" class="btn btn-primary" id="pk-m-ok"></button></div>' +
    '</div></div></div>';

  var pk = null, pkFilter = 'all', pkTimer = null, pkCur = null, pkAutoRefresh = false;

  function pkIcon(p) { return '<span class="mod-ic">' + (PKG_ICONS[p.icon] || PKG_ICONS.box) + '</span>'; }

  function ago(epoch) {
    if (!epoch) return 'jamais lu';
    var s = Math.max(0, Date.now() / 1000 - epoch);
    if (s < 3600) return 'lu il y a ' + Math.max(1, Math.round(s / 60)) + ' min';
    if (s < 172800) return 'lu il y a ' + Math.round(s / 3600) + ' h';
    return 'lu il y a ' + Math.round(s / 86400) + ' jours';
  }

  function pkBadge(p) {
    if (p.installed && p.toVerified) return badge('bg-danger', 'Non vérifié') + ' ' + badge('bg-light text-success border', 'Version vérifiée disponible');
    if (p.installed && p.update) return badge('bg-warning text-dark', 'Mise à jour ' + esc(p.update));
    if (p.installed) return badge('bg-success', 'Installé') + (p.verified ? '' : ' ' + badge('bg-danger', 'Non vérifié'));
    if (p.availableFrom === 'livre') return badge('bg-light text-muted border', 'Livré avec la box');
    return badge('bg-light text-muted border', 'Vérifié LiXee');
  }

  function pkRender() {
    if (!pk) return;
    var c = pk.catalog || {};
    $('#pk-cat').html((c.error ? '<span class="text-danger">' + esc(c.error) + '</span> · ' : '') +
      'Catalogue ' + esc(ago(c.fetched)) + (c.custom ? ' <span class="badge bg-warning text-dark">essai</span>' : '') +
      (pk.busy ? ' <span class="spinner-border spinner-border-sm"></span>' : ''));
    var nInst = pk.packages.filter(function(p) { return p.installed; }).length;
    $('#pk-filters').html(PK_CATS.map(function(x) {
      var on = x[0] === pkFilter;
      return '<button type="button" class="btn btn-sm ' + (on ? 'btn-primary' : 'btn-outline-secondary') + ' pk-f" data-f="' + x[0] + '">' +
        x[1] + (x[0] === 'installed' ? ' (' + nInst + ')' : '') + '</button>';
    }).join(''));
    $('#pk-note').html(pk.ipOn ? '' : '<div class="alert alert-warning py-2 small mb-2">Les paquets créent des appareils IP : ' +
      'activez d\'abord <b>Appareils IP</b> ci-dessus.</div>');
    var list = pk.packages.filter(function(p) {
      if (pkFilter === 'installed') return p.installed;
      return pkFilter === 'all' || p.category === pkFilter;
    }).sort(function(a, b) { return (b.installed ? 1 : 0) - (a.installed ? 1 : 0) || String(a.name).localeCompare(String(b.name)); });
    var h = '';
    list.forEach(function(p) {
      var ver = p.installed ? p.version : p.available;
      var info = esc(p.description || '');
      if (p.installed && p.devices) info += ' · <span class="text-body">' + p.devices + ' appareil' + (p.devices > 1 ? 's' : '') + '</span>';
      var btn = p.installed ? (p.toVerified ? 'Remplacer' : p.update ? 'Mettre à jour' : 'Régler') : 'Installer';
      h += '<li class="list-group-item d-flex flex-wrap align-items-center gap-3">' + pkIcon(p) +
        '<div style="flex:1 1 220px;min-width:0"><div class="fw-semibold">' + esc(p.name || p.id) +
          ' <span class="small text-muted fw-normal">· ' + esc(p.author || '') + (ver ? ' · ' + esc(ver) : '') + '</span></div>' +
          '<div class="small text-muted">' + info + '</div></div>' + pkBadge(p) +
        '<button type="button" class="btn btn-sm ' + (p.installed && !p.update ? 'btn-outline-secondary' : 'btn-primary') +
          ' pk-open" data-id="' + esc(p.id) + '"' + (pk.busy ? ' disabled' : '') + '>' + btn + '</button></li>';
    });
    if (!list.length) h += '<li class="list-group-item small text-muted">' +
      (pkFilter === 'installed' ? 'Aucun paquet installé.' : 'Aucun paquet dans cette catégorie.') + '</li>';
    h += '<li class="list-group-item d-flex flex-wrap align-items-center gap-3">' + pkIcon({ icon: 'box' }) +
      '<div style="flex:1 1 220px;min-width:0"><div class="fw-semibold">Installer depuis un fichier</div>' +
      '<div class="small text-muted">Paquet de la communauté ou écrit par un assistant IA (non vérifié)</div></div>' +
      '<button type="button" class="btn btn-sm btn-outline-secondary" id="pk-file-btn"' + (pk.busy ? ' disabled' : '') + '>Choisir un fichier</button></li>';
    $('#pk-list').html(h);
  }

  function pkSet(d) {
    pk = d;
    pkRender();
    clearTimeout(pkTimer);
    if (d.busy) pkTimer = setTimeout(pkLoad, 1500);
    return d;
  }

  function pkLoad() {
    if (!$('#pk-list').length) return;                    // page quittee
    return $.ajax({ url: '/api/packages', dataType: 'json', cache: false, global: false }).done(function(d) {
      var wasBusy = pk && pk.busy;
      pkSet(d);
      if (wasBusy && !d.busy) pkDone(d);
      // Catalogue relu au plus une fois par jour, a l'ouverture de la page
      if (!pkAutoRefresh && !d.busy && Date.now() / 1000 - ((d.catalog || {}).fetched || 0) > 86400) {
        pkAutoRefresh = true;
        A.postJSON('/api/packages', { action: 'refresh' }).done(pkSet);
      }
    }).fail(function(x) {
      $('#pk-list').html('<li class="list-group-item text-danger">' + A.apiErrorMsg(x, 'Lecture impossible') + '</li>');
    });
  }

  /** Fin d'une operation de fond (catalogue, telechargement). */
  function pkDone(d) {
    if ($('#pk-modal').hasClass('show') && pkCur && pkCur.waiting) {
      pkCur.waiting = false;
      if (d.ok) { bootstrap.Modal.getOrCreateInstance(document.getElementById('pk-modal')).hide(); A.showAlert(esc(d.message)); pkAfter(); }
      else { $('#pk-m-err').text(d.message || 'Échec'); $('#pk-m-ok').prop('disabled', false).text(pkCur.okText); }
    } else if (d.message) {
      A.showAlert(esc(d.message), d.ok ? 'success' : 'danger');
    }
  }

  function pkAfter() {
    if (A.refreshModules) A.refreshModules();             // menu Freebox...
    load();
  }

  function permLines(p) {
    var pr = p.permissions || {}, rq = p.requires || {}, l = [];
    (pr.internet || []).forEach(function(h) { l.push('joindre <b>' + esc(h) + '</b> (Internet, HTTPS)'); });
    if (pr.lan) l.push('interroger des appareils de votre réseau local');
    if (rq.driver) l.push('utiliser le pilote intégré <b>' + esc(rq.driver) + '</b>');
    l.push(pr.control ? 'commander des appareils' : '<span class="text-muted">ne commande aucun appareil</span>');
    return l;
  }

  function settingField(s, p) {
    var vals = p.values || {}, id = 'pk-s-' + esc(s.key), v = vals[s.key];
    var lab = '<label class="form-label small mb-1" for="' + id + '">' + esc(s.label || s.key) + (s.required ? ' *' : '') + '</label>';
    var help = s.help ? '<div class="form-text">' + esc(s.help) + '</div>' : '';
    if (s.type === 'secret') {
      return '<div class="mb-2">' + lab + '<input type="password" class="form-control form-control-sm pk-set" id="' + id + '" data-k="' + esc(s.key) +
        '" autocomplete="off" placeholder="' + (v === true ? 'inchangé' : '') + '">' + help + '</div>';
    }
    if (v === undefined || v === true) v = s.default !== undefined ? s.default : '';
    return '<div class="mb-2">' + lab + '<input type="' + (s.type === 'number' ? 'number' : 'text') + '" step="any" ' +
      'class="form-control form-control-sm pk-set" id="' + id + '" data-k="' + esc(s.key) + '" value="' + esc(String(v)) + '">' + help + '</div>';
  }

  /** Recherche de ville (Open-Meteo, depuis le navigateur) pour les reglages lat / lon. */
  function geoBlock() {
    return '<div class="mb-2"><label class="form-label small mb-1" for="pk-geo">Ville</label><div class="input-group input-group-sm">' +
      '<input type="text" class="form-control" id="pk-geo" placeholder="Lyon"><button type="button" class="btn btn-outline-secondary" id="pk-geo-go">Chercher</button></div>' +
      '<div class="small mt-1" id="pk-geo-res"></div></div>';
  }

  function pkOpen(p, fileDoc) {
    var installed = !!p.installed, upd = installed && p.update;
    pkCur = { p: p, file: fileDoc || null, waiting: false };
    var swap = upd && p.toVerified;                    // fichier remplace par la version du catalogue
    pkCur.okText = fileDoc ? 'Installer' : swap ? 'Remplacer' : upd ? 'Mettre à jour' : installed ? 'Enregistrer' : 'Installer';
    var title = (fileDoc ? 'Installer ' : swap ? 'Remplacer ' : upd ? 'Mettre à jour ' : installed ? '' : 'Installer ') + (p.name || p.id);
    $('#pk-m-ic').html(PKG_ICONS[p.icon] || PKG_ICONS.box);
    $('#pk-m-title').text(title);
    var trust = fileDoc ? '<span class="text-danger">Non vérifié : fichier hors catalogue, installez-le seulement si vous en connaissez l\'auteur</span>'
      : installed && !p.verified ? '<span class="text-danger">Non vérifié (installé depuis un fichier)</span>'
      : '<span class="text-success">&#10003; ' + (p.availableFrom === 'livre' && !installed ? 'livré avec le firmware' : 'vérifié par LiXee') + '</span>';
    $('#pk-m-sub').html(esc(p.author || '') + ' · ' + esc((installed ? p.version : p.available) || (p.version || '')) +
      (upd && !swap ? ' → ' + esc(p.update) : '') + ' · ' + trust);
    var b = '';
    if (swap) b += '<div class="alert alert-success py-2 small mb-2">Ce paquet a été installé depuis un fichier. La version ' + esc(p.update) +
      ' vérifiée par LiXee le remplace ; ses appareils et leur historique sont conservés.</div>';
    if (p.description) b += '<p class="small mb-2">' + esc(p.description) + '</p>';
    if (!installed || upd || fileDoc) {
      b += '<div class="small text-muted mb-1">Ce paquet pourra :</div><ul class="small mb-3 ps-3">' +
        permLines(p).map(function(x) { return '<li>' + x + '</li>'; }).join('') + '</ul>';
    }
    var sets = p.settings || [];
    var keys = sets.map(function(s) { return s.key; });
    if (keys.indexOf('lat') >= 0 && keys.indexOf('lon') >= 0) b += geoBlock();
    sets.forEach(function(s) { b += settingField(s, p); });
    var page = /^#[A-Za-z0-9_-]{1,31}$/.test(p.page || '') ? p.page : '';   // jamais javascript: ni autre site
    if (installed && page) b += '<a class="small" href="' + page + '" id="pk-m-page">Ouvrir la page ' + esc(p.name) + '</a>';
    if (installed && !sets.length && !page && !upd) b += '<p class="small text-muted mb-0">Aucun réglage.</p>';
    b += '<div class="small text-danger mt-2" id="pk-m-err"></div>';
    $('#pk-m-body').html(b);
    $('#pk-m-del').toggleClass('d-none', !installed || !!fileDoc);
    var showOk = !installed || upd || fileDoc || sets.length;
    $('#pk-m-ok').text(pkCur.okText).prop('disabled', false).toggleClass('d-none', !showOk);
    bootstrap.Modal.getOrCreateInstance(document.getElementById('pk-modal')).show();
  }

  function pkSubmit() {
    if (!pkCur) return;
    var p = pkCur.p, settings = {};
    $('#pk-m-body .pk-set').each(function() { settings[$(this).attr('data-k')] = this.value; });
    var installed = !!p.installed, body;
    if (pkCur.file) body = { action: 'file', package: pkCur.file, settings: settings };
    else if (installed && !p.update) body = { action: 'settings', id: p.id, settings: settings };
    else body = { action: 'install', id: p.id, settings: settings };
    $('#pk-m-err').text('');
    $('#pk-m-ok').prop('disabled', true).html('<span class="spinner-border spinner-border-sm"></span>');
    A.postJSON('/api/packages', body).done(function(d) {
      pkSet(d);
      if (d.busy) { pkCur.waiting = true; return; }        // telechargement en fond
      bootstrap.Modal.getOrCreateInstance(document.getElementById('pk-modal')).hide();
      A.showAlert(esc(d.message || 'Enregistré'));
      pkAfter();
    }).fail(function(x) {
      $('#pk-m-err').html(A.apiErrorMsg(x, 'Échec'));
      $('#pk-m-ok').prop('disabled', false).text(pkCur.okText);
      if (x.responseJSON) pkSet(x.responseJSON);
    });
  }

  function pkUninstall() {
    var p = pkCur && pkCur.p;
    if (!p || !window.confirm('Désinstaller ' + (p.name || p.id) + ' ? Ses appareils et leurs historiques seront retirés.')) return;
    A.postJSON('/api/packages', { action: 'uninstall', id: p.id }).done(function(d) {
      pkSet(d);
      bootstrap.Modal.getOrCreateInstance(document.getElementById('pk-modal')).hide();
      A.showAlert(esc(d.message || 'Désinstallé'));
      pkAfter();
    }).fail(function(x) { $('#pk-m-err').html(A.apiErrorMsg(x, 'Échec')); });
  }

  function pkGeo() {
    var q = $.trim($('#pk-geo').val());
    if (!q) { $('#pk-geo-res').html('<span class="text-danger">Saisissez une ville</span>'); return; }
    $('#pk-geo-res').html('<span class="spinner-border spinner-border-sm"></span>');
    $.ajax({ url: 'https://geocoding-api.open-meteo.com/v1/search', data: { name: q, count: 5, language: 'fr', format: 'json' },
             dataType: 'json', global: false }).done(function(d) {
      var r = (d && d.results) || [];
      if (!r.length) { $('#pk-geo-res').html('<span class="text-danger">Ville introuvable</span>'); return; }
      $('#pk-geo-res').html(r.map(function(x, i) {
        return '<a href="#" class="pk-geo-pick d-block" data-i="' + i + '">' + esc(x.name) + ' <span class="text-muted">(' +
          esc([x.admin2 || x.admin1, x.country].filter(Boolean).join(', ')) + ')</span></a>';
      }).join(''));
      $('#pk-geo-res').data('r', r);
    }).fail(function() {
      $('#pk-geo-res').html('<span class="text-danger">Recherche impossible : saisissez la latitude et la longitude</span>');
    });
  }

  function pkInit() {
    pk = null;
    pkFilter = 'all';
    pkLoad();
    $('#pk-filters').on('click', '.pk-f', function() { pkFilter = $(this).attr('data-f'); pkRender(); });
    $('#pk-refresh').on('click', function() {
      A.postJSON('/api/packages', { action: 'refresh' }).done(pkSet)
        .fail(function(x) { A.showAlert(A.apiErrorMsg(x, 'Catalogue illisible'), 'danger'); });
    });
    $('#pk-list').on('click', '.pk-open', function() {
      var id = $(this).attr('data-id');
      var p = (pk.packages || []).filter(function(x) { return x.id === id; })[0];
      if (p) pkOpen(p);
    });
    $('#pk-list').on('click', '#pk-file-btn', function() { $('#pk-file').val('').trigger('click'); });
    $('#pk-file').on('change', function() {
      var f = this.files && this.files[0];
      if (!f) return;
      if (f.size > 48 * 1024) { A.showAlert('Fichier trop grand (48 Ko au plus)', 'danger'); return; }
      var rd = new FileReader();
      rd.onload = function() {
        var doc;
        try { doc = JSON.parse(rd.result); } catch (e) { A.showAlert('Fichier illisible : JSON attendu', 'danger'); return; }
        if (!doc || typeof doc !== 'object' || !doc.id) { A.showAlert('Ce fichier n\'est pas un paquet LiXee', 'danger'); return; }
        pkOpen($.extend({}, doc, { installed: false }), doc);
      };
      rd.readAsText(f);
    });
    $('#pk-m-ok').on('click', pkSubmit);
    $('#pk-m-del').on('click', pkUninstall);
    $('#pk-m-body').on('click', '#pk-geo-go', pkGeo);
    $('#pk-m-body').on('keydown', '#pk-geo', function(e) { if (e.key === 'Enter') { e.preventDefault(); pkGeo(); } });
    $('#pk-m-body').on('click', '.pk-geo-pick', function(e) {
      e.preventDefault();
      var x = ($('#pk-geo-res').data('r') || [])[+$(this).attr('data-i')];
      if (!x) return;
      $('#pk-s-lat').val(Math.round(x.latitude * 1e4) / 1e4);
      $('#pk-s-lon').val(Math.round(x.longitude * 1e4) / 1e4);
      if ($('#pk-s-place').length) $('#pk-s-place').val(x.name);
      $('#pk-geo-res').html('<span class="text-success">' + esc(x.name) + ' retenu</span>');
    });
    $('#pk-m-body').on('click', '#pk-m-page', function() {
      bootstrap.Modal.getOrCreateInstance(document.getElementById('pk-modal')).hide();
    });
  }

  A.registerPage('configModules', pageConfigModules);
})();
