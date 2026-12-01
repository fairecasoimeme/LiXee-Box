// ============================================================================
// LiXee-Box - Freebox (#freebox), menu Config (IP_DEVICES.md §16)
//
// Pilote Freebox OS du module Appareils IP :
//  - acces : adresse, demande d'autorisation validee sur l'ecran de la Freebox,
//    droit "Modification des reglages" (WiFi, redemarrage) ;
//  - connexion Internet, WiFi, redemarrage : appareil IP "Freebox" (sa fiche,
//    ses actions par /api/zigbee/action) ;
//  - presence : appareils du reseau vus par la Freebox, chacun suivi devient
//    un appareil IP "Freebox-Presence" (occupation 0406).
// API : /api/ip/fbx/* (web_ipdev.cpp), /api/ip/devices, /api/zigbee/cards.
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  var st = null;          // etat du pilote (/api/ip/fbx/status)
  var devices = [];       // appareils IP (/api/ip/devices)
  var cards = {};         // fiches (etats formates) par id
  var hosts = null;       // appareils du reseau (Freebox)
  var phonesOnly = true;
  var gen = 0;

  var AUTH = {
    none:    ['bg-secondary', 'Non autorisé'],
    pending: ['bg-info text-dark', 'En attente de validation'],
    granted: ['bg-success', 'Autorisé'],
    denied:  ['bg-danger', 'Refusé sur la Freebox'],
    timeout: ['bg-warning text-dark', 'Non validé à temps'],
    unknown: ['bg-warning text-dark', 'Accès révoqué'],
    error:   ['bg-danger', 'Erreur']
  };
  var TYPES = { smartphone: 'Téléphone', tablet: 'Tablette', laptop: 'Portable', workstation: 'Ordinateur',
                television: 'TV', freebox_player: 'Player Freebox', multimedia_device: 'Multimédia',
                vg_console: 'Console', printer: 'Imprimante', nas: 'NAS', ip_camera: 'Caméra',
                networking_device: 'Réseau', other: 'Autre' };

  function onPage() { return (window.location.hash.replace('#', '').split('?')[0]) === 'freebox'; }

  // Section redessinee seulement si son contenu change, et jamais pendant une
  // saisie : le rafraichissement de 5 s ne casse ni un clic ni une frappe
  function setHtml(sel, html) {
    var $e = $(sel);
    if ($e.data('html') === html) return;
    var act = document.activeElement;
    if (act && $e[0] && $e[0].contains(act) && act.tagName === 'INPUT' && act.type === 'text') return;
    $e.data('html', html).html(html);
  }
  function msg(sel, cls, html) { $(sel).html(html ? '<div class="alert alert-' + cls + ' py-2 mb-0 small">' + html + '</div>' : ''); }

  /** Cle d'appareil (EUI-64) d'une MAC, comme ip_devices_mac_key(). */
  function macKey(mac) {
    var h = String(mac || '').replace(/[^0-9a-f]/gi, '').toUpperCase();
    return h.length === 12 ? h.slice(0, 6) + 'FFFE' + h.slice(6) : '';
  }

  function ago(ts) {
    if (!ts) return '—';
    var s = Math.max(0, Math.round(Date.now() / 1000 - ts));
    if (s < 90) return 'à l\'instant';
    if (s < 3600) return 'il y a ' + Math.round(s / 60) + ' min';
    if (s < 86400) return 'il y a ' + Math.round(s / 3600) + ' h';
    return 'il y a ' + Math.round(s / 86400) + ' j';
  }

  function freeboxDev() { return devices.filter(function(d) { return d.model === 'Freebox'; })[0]; }
  function tracked() { return devices.filter(function(d) { return d.model === 'Freebox-Presence'; }); }
  function stateOf(id, name) {
    var c = cards[id];
    var s = c && (c.states || []).filter(function(x) { return x.n === name; })[0];
    return s ? s.v : null;
  }

  // ---------------------------------------------------------------- acces
  function renderAccess() {
    if (!st) return;
    if (st.enabled === false) {
      setHtml('#fbx-access', '<div class="alert alert-warning mb-0">Module Freebox inactif : activez-le dans ' +
        '<a href="#configModules">Système &gt; Modules</a>.</div>');
      return;
    }
    if (!st.module) {
      setHtml('#fbx-access', '<div class="alert alert-warning mb-0">Activez d\'abord le module dans <a href="#ipConfig">Appareils IP</a> : ' +
        'la Freebox et les téléphones suivis en sont des appareils.</div>');
      return;
    }
    var a = AUTH[st.auth] || AUTH.none, fb = freeboxDev();
    var h = '<div class="d-flex flex-wrap align-items-center gap-2 mb-2"><span class="badge ' + a[0] + '">' + a[1] + '</span>' +
      (st.deviceName ? '<span class="small text-muted">' + esc(st.deviceName) + (st.apiVersion ? ' · API v' + st.apiVersion : '') + '</span>' : '') + '</div>';
    h += '<div class="row g-2 align-items-end mb-2"><div class="col-md-5"><label class="form-label small mb-0">Adresse de la Freebox</label>' +
      '<input class="form-control" id="fbx-host" value="' + esc(st.host || 'mafreebox.freebox.fr') + '"></div>' +
      '<div class="col-md-7 d-flex flex-wrap gap-2">' +
      (fb ? '' : '<button type="button" class="btn btn-primary" id="fbx-setup">Ajouter la Freebox</button>') +
      (fb && st.auth !== 'granted' && st.auth !== 'pending' ? '<button type="button" class="btn btn-primary" id="fbx-auth">Demander l\'autorisation</button>' : '') +
      (st.auth === 'granted' ? '<button type="button" class="btn btn-outline-secondary" id="fbx-forget">Oublier l\'accès</button>' : '') +
      '</div></div>';
    if (st.auth === 'pending') {
      h += '<div class="alert alert-info py-2 small mb-2">Validez la demande de <b>LiXee-Box</b> sur l\'écran du serveur Freebox ' +
        '(flèche droite puis OK)' + (st.authLeft > 0 ? ' : encore ' + st.authLeft + ' s.' : '.') + '</div>';
    }
    if (st.auth === 'granted') {
      h += st.session && !st.settings
        ? '<div class="alert alert-warning py-2 small mb-2">Le droit <b>Modification des réglages</b> n\'est pas accordé : WiFi et redémarrage ' +
          'refusés. Dans Freebox OS : Paramètres de la Freebox &gt; Gestion des accès &gt; Applications &gt; LiXee-Box.</div>'
        : (st.session ? '<div class="small text-success mb-2">Session ouverte, droit « Modification des réglages » accordé.</div>' : '');
    }
    if (st.lastError) h += '<div class="small text-danger">' + esc(st.lastError) + '</div>';
    h += '<div class="form-text">Une première fois : <b>Ajouter la Freebox</b>, puis <b>Demander l\'autorisation</b> et valider sur l\'écran ' +
      'du serveur. Le jeton reçu reste dans la box. Les échanges se font en HTTPS, certificat Freebox vérifié.</div>';
    setHtml('#fbx-access', h);
  }

  // ---------------------------------------------------------------- Freebox
  function renderBox() {
    var fb = freeboxDev();
    if (!fb) { setHtml('#fbx-box', '<p class="text-muted small mb-0">La Freebox n\'est pas encore ajoutée.</p>'); return; }
    var net = stateOf(fb.id, 'Internet (1 en ligne, 0 coupe)'), wifi = stateOf(fb.id, 'WiFi');
    var tile = function(l, v) { return '<div class="col-6 col-md-3"><div class="border rounded p-2 h-100"><div class="small text-muted">' + l + '</div><div class="fs-5">' + v + '</div></div></div>'; };
    var num = function(n, u) { var v = stateOf(fb.id, n); return v == null ? '—' : esc(v) + ' ' + u; };
    var wifiOn = wifi === '01' || wifi === '1' || wifi === 'allumé';
    setHtml('#fbx-box', 
      '<div class="d-flex flex-wrap align-items-center gap-2 mb-2"><b>Connexion Internet</b> ' +
        (net == null ? '<span class="badge bg-secondary">inconnue</span>' : Number(net) === 1 ? '<span class="badge bg-success">En ligne</span>' : '<span class="badge bg-danger">Coupée</span>') +
        ' <a class="small ms-auto" href="#device?ieee=' + esc(fb.id) + '">Fiche de la Freebox</a></div>' +
      '<div class="row g-2 mb-3">' + tile('Débit descendant', num('Debit descendant', 'kb/s')) + tile('Débit montant', num('Debit montant', 'kb/s')) +
        tile('Bande passante', num('Bande passante descendante', 'Mb/s')) + tile('En marche depuis', num('En marche depuis', 'h')) + '</div>' +
      '<div class="d-flex flex-wrap align-items-center gap-3">' +
        '<div class="form-check form-switch mb-0"><input class="form-check-input" type="checkbox" id="fbx-wifi"' + (wifiOn ? ' checked' : '') + (wifi == null ? ' disabled' : '') + '>' +
        '<label class="form-check-label" for="fbx-wifi">WiFi</label></div>' +
        '<button type="button" class="btn btn-sm btn-outline-danger ms-auto" id="fbx-reboot">Redémarrer la Freebox</button></div>' +
      '<div class="form-text">WiFi et redémarrage sont aussi des actions de l\'appareil « Freebox » : règles, groupes d\'actions, Matter, assistants IA.</div>' +
      '<div id="fbx-box-msg" class="mt-2"></div>');
  }

  // ---------------------------------------------------------------- presence
  function renderHosts() {
    var tr = tracked(), byKey = {};
    tr.forEach(function(d) { byKey[d.id] = d; });
    if (!hosts) {
      setHtml('#fbx-hosts', '<p class="text-muted small mb-0">' + (st && st.auth === 'granted' ? 'Liste en cours de lecture…' : 'Disponible une fois l\'accès autorisé.') + '</p>');
      return;
    }
    var list = hosts.filter(function(h) { return h.mac; }).map(function(h) {
      var k = macKey(h.mac);
      return { h: h, key: k, dev: byKey[k] };
    }).filter(function(x) {
      return !phonesOnly || x.dev || x.h.host_type === 'smartphone' || x.h.host_type === 'tablet';
    }).sort(function(a, b) {
      if (!!a.dev !== !!b.dev) return a.dev ? -1 : 1;
      return (b.h.last_activity || 0) - (a.h.last_activity || 0);
    });
    setHtml('#fbx-hosts', '<div class="table-responsive"><table class="table table-sm align-middle mb-0 small"><thead><tr>' +
      '<th style="width:7%">Suivi</th><th>Appareil</th><th>Type</th><th>Présence</th><th>Vu</th></tr></thead><tbody>' +
      (list.length ? list.map(function(x) {
        var pres = x.dev ? stateOf(x.dev.id, 'Presence') : null;
        var badge = x.dev ? (pres == null ? '<span class="badge bg-secondary">…</span>' : Number(pres) ? '<span class="badge bg-success">Présent</span>' : '<span class="badge bg-secondary">Absent</span>') : '<span class="text-muted">—</span>';
        return '<tr><td><input type="checkbox" class="form-check-input fbx-track" data-ref="' + esc(x.h.id) + '" data-mac="' + esc(x.h.mac) + '" data-name="' + esc(x.h.primary_name || '') + '"' + (x.dev ? ' checked' : '') + '></td>' +
          '<td>' + (x.dev ? '<a href="#device?ieee=' + esc(x.dev.id) + '">' + esc(x.dev.alias || x.h.primary_name || x.h.mac) + '</a>' : esc(x.h.primary_name || x.h.mac)) +
            (x.h.vendor_name ? '<div class="text-muted">' + esc(x.h.vendor_name) + '</div>' : '') + '</td>' +
          '<td>' + esc(TYPES[x.h.host_type] || x.h.host_type || '') + '</td><td>' + badge + '</td><td>' + ago(x.h.last_activity) + '</td></tr>';
      }).join('') : '<tr><td colspan="5" class="text-muted">Aucun appareil' + (phonesOnly ? ' de type téléphone ou tablette' : '') + '.</td></tr>') +
      '</tbody></table></div>');
  }

  // ---------------------------------------------------------------- chargement
  function load() {
    var my = gen;
    return $.when($.getJSON('/api/ip/fbx/status'), $.getJSON('/api/ip/devices'), $.getJSON('/api/zigbee/cards'))
      .then(function(s, d, c) {
        if (my !== gen || !onPage()) return;
        st = s[0];
        devices = (d[0] && d[0].devices) || [];
        cards = {};
        ((c[0] && c[0].devices) || []).forEach(function(x) { cards[x.ieee] = x; });
        if (!$('#fbx-away').data('edited')) $('#fbx-away').val(st.awayMin || 15);   // saisie en cours gardee
        renderAccess();
        renderBox();
        if (st.auth === 'granted' && (hosts === null || st.hostsAge < 0)) refreshHosts(false);
        else renderHosts();
      }, function(xhr) { msg('#fbx-msg', 'danger', esc(A.apiErrorText(xhr))); });
  }

  /** Liste des appareils du reseau : demandee a la tache, relue quand elle est fraiche. */
  function refreshHosts(force) {
    var my = gen;
    var get = function(tries) {
      $.getJSON('/api/ip/fbx/hosts').then(function(h) {
        if (my !== gen || !onPage()) return;
        $.getJSON('/api/ip/fbx/status').then(function(s) {
          st = s;
          if ($.isArray(h) && s.hostsAge >= 0 && s.hostsAge < 10) { hosts = h; renderHosts(); return; }
          if (tries > 0) setTimeout(function() { get(tries - 1); }, 1500);
          else { if ($.isArray(h)) hosts = h; renderHosts(); renderAccess(); }
        });
      });
    };
    if (force || hosts === null) A.postJSON('/api/ip/fbx/hosts', {}).always(function() { get(8); });
    else get(0);
  }

  function action(name, okText) {
    var fb = freeboxDev();
    if (!fb) return;
    A.postJSON('/api/zigbee/action', { ieee: fb.id, name: name }).then(function() {
      msg('#fbx-box-msg', 'success', okText);
      setTimeout(load, 3000);
    }, function(xhr) { msg('#fbx-box-msg', 'danger', esc(A.apiErrorText(xhr))); });
  }

  // ---------------------------------------------------------------- page
  function page() {
    ++gen;
    st = null; hosts = null; devices = []; cards = {};
    A.setContent('<div class="container py-3">' +
      '<h4>Freebox</h4>' +
      '<p class="text-muted small">La box se connecte à l\'API locale de la Freebox (Freebox OS) : connexion Internet, WiFi, redémarrage, ' +
        'et présence des téléphones vue par la Freebox. Le Player (Pop, Delta) n\'est pas pilotable par cette API.</p>' +
      '<div id="fbx-msg" class="mb-2"></div>' +
      '<div class="card shadow-sm mb-3"><div class="card-body"><h6 class="card-title">Accès à la Freebox</h6><div id="fbx-access">…</div></div></div>' +
      '<div class="card shadow-sm mb-3"><div class="card-body"><h6 class="card-title">Connexion et WiFi</h6><div id="fbx-box">…</div></div></div>' +
      '<div class="card shadow-sm mb-3"><div class="card-body">' +
        '<div class="d-flex flex-wrap align-items-center gap-2 mb-2"><h6 class="card-title mb-0">Présence</h6>' +
          '<div class="form-check form-switch mb-0 ms-3"><input class="form-check-input" type="checkbox" id="fbx-phones" checked>' +
          '<label class="form-check-label small" for="fbx-phones">Téléphones et tablettes seulement</label></div>' +
          '<button type="button" class="btn btn-sm btn-outline-secondary ms-auto" id="fbx-hosts-refresh">Actualiser</button></div>' +
        '<div id="fbx-hosts"></div>' +
        '<div class="d-flex flex-wrap align-items-center gap-2 mt-2 small"><span>Absent après</span>' +
          '<input class="form-control form-control-sm" id="fbx-away" style="width:70px" inputmode="numeric">' +
          '<span>min sans activité (un téléphone en veille se tait parfois)</span>' +
          '<button type="button" class="btn btn-sm btn-outline-primary" id="fbx-away-save">Enregistrer</button></div>' +
        '<div class="form-text">Chaque appareil suivi devient un détecteur de présence (fiche, règles, chauffage, Matter). ' +
          'La fiche de la Freebox indique aussi « Quelqu\'un à la maison ». Les téléphones récents utilisent une adresse MAC ' +
          'propre à chaque réseau WiFi : elle reste stable sur le vôtre.</div>' +
      '</div></div>' +
      '</div>');

    var $c = $('#page-content');
    $c.off('.fbx');
    $c.on('click.fbx', '#fbx-setup', function() {
      $(this).prop('disabled', true);
      A.postJSON('/api/ip/fbx/setup', { host: $.trim($('#fbx-host').val()) }).then(function(r) {
        msg('#fbx-msg', 'success', esc(r.message || 'Freebox ajoutée') + ' Demandez maintenant l\'autorisation.');
        load();
      }, function(xhr) { msg('#fbx-msg', 'danger', esc(A.apiErrorText(xhr))); load(); });
    });
    $c.on('click.fbx', '#fbx-auth', function() {
      $(this).prop('disabled', true);
      A.postJSON('/api/ip/fbx/authorize', {}).then(function(r) { msg('#fbx-msg', 'info', esc(r.message)); setTimeout(load, 2500); },
        function(xhr) { msg('#fbx-msg', 'danger', esc(A.apiErrorText(xhr))); });
    });
    $c.on('click.fbx', '#fbx-forget', function() {
      if (!window.confirm('Oublier l\'accès à la Freebox ? Il faudra une nouvelle autorisation.')) return;
      A.postJSON('/api/ip/fbx/forget', {}).then(function(r) { msg('#fbx-msg', 'info', esc(r.message)); load(); });
    });
    $c.on('change.fbx', '#fbx-wifi', function() {
      var on = this.checked;
      if (!on && !window.confirm('Couper le WiFi de la Freebox ? Les appareils en WiFi (et peut-être la LiXee-Box) seront déconnectés.')) {
        this.checked = true;
        return;
      }
      action(on ? 'WiFi ON' : 'WiFi OFF', on ? 'WiFi allumé.' : 'WiFi coupé.');
    });
    $c.on('click.fbx', '#fbx-reboot', function() {
      if (window.confirm('Redémarrer la Freebox ? Internet sera coupé quelques minutes.')) action('Redemarrer la Freebox', 'Redémarrage demandé.');
    });
    $c.on('change.fbx', '#fbx-phones', function() { phonesOnly = this.checked; renderHosts(); });
    $c.on('click.fbx', '#fbx-hosts-refresh', function() { refreshHosts(true); });
    $c.on('change.fbx', '.fbx-track', function() {
      var $t = $(this), on = this.checked;
      // attr et non data : un nom "1234" ou "true" resterait une chaine
      A.postJSON('/api/ip/fbx/track', { ref: $t.attr('data-ref'), mac: $t.attr('data-mac'), name: $t.attr('data-name'), on: on })
        .then(function() { load(); }, function(xhr) { $t.prop('checked', !on); msg('#fbx-msg', 'danger', esc(A.apiErrorText(xhr))); });
    });
    $c.on('input.fbx', '#fbx-away', function() { $(this).data('edited', true); });
    $c.on('click.fbx', '#fbx-away-save', function() {
      $('#fbx-away').data('edited', false);
      A.postJSON('/api/ip/fbx/config', { awayMin: Number($('#fbx-away').val()) || 15 })
        .then(function(r) { msg('#fbx-msg', 'success', esc(r.message)); });
    });

    load();
    A.pageInterval(function() {
      if (st && st.auth === 'pending') return load();
      return load();
    }, 5000);
  }

  A.registerPage('freebox', page);
})();
