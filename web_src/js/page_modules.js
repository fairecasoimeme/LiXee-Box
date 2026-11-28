// ============================================================================
// Page Config > Modules (#configModules) : materiel detecte et modules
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
    { k: 'fbx',    name: 'Freebox',            icon: '#freebox',    page: '#freebox',     desc: 'Débits, WiFi, présence des téléphones', need: 'Nécessite Appareils IP' },
    { k: 'mcp',    name: 'Assistants IA',      icon: '#configMcp',  page: '#configMcp',   desc: 'Claude, ChatGPT, Mistral (serveur MCP)' },
    { k: 'mqtt',   name: 'MQTT',               icon: '#mqtt',       page: '#mqtt',        desc: 'Envoi vers un broker (Home Assistant, Jeedom…)' },
    { k: 'push',   name: 'Notifications push', icon: '#webpush',    page: '#webpush',     desc: 'Alertes sur le téléphone (Web Push)' }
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
    if (m.k === 'fbx' && !s.avail) return badge('bg-light text-muted border', 'Indisponible');
    if (!s.on) return badge('bg-light text-muted border', 'Inactif');
    if (m.k === 'mqtt' && !s.setup) return badge('bg-warning text-dark', 'Serveur à régler');
    if (m.k === 'mqtt' && !s.connected) return badge('bg-warning text-dark', 'Non connecté');
    return badge('bg-success', 'Actif');
  }

  function modNote(m, s) {
    if (m.k === 'fbx') return s.avail ? '' : m.need;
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
      h += '<li class="list-group-item d-flex align-items-center gap-3">' + iconOf(x) +
        '<div class="flex-grow-1"><div class="fw-semibold">' + esc(x.name) + '</div>' +
        '<div class="small text-muted">' + esc(yes ? x.yes : x.no) + '</div></div>' +
        (yes ? badge('bg-success', 'Détecté') : badge('bg-light text-muted border', 'Absent')) + '</li>';
    });
    $('#mods-hw').html(h);

    h = '';
    MODS.forEach(function(m) {
      var s = d.modules[m.k];
      if (!s) return;
      var note = modNote(m, s);
      var dis = m.k === 'fbx' && !s.avail;
      h += '<li class="list-group-item d-flex flex-wrap align-items-center gap-3" data-k="' + m.k + '">' + iconOf(m) +
        '<div class="flex-grow-1" style="min-width:180px"><div class="fw-semibold">' + esc(m.name) + '</div>' +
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

        '<div class="card mb-3" style="border-style:dashed"><div class="card-body">' +
          '<h5 class="card-title">Paquets complémentaires <small class="text-muted fw-normal">à venir</small></h5>' +
          '<p class="small text-muted mb-0">Météo, Tempo, EcoWatt… à installer depuis le catalogue LiXee ou un fichier de la communauté.</p>' +
        '</div></div>' +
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
  }

  A.registerPage('configModules', pageConfigModules);
})();
