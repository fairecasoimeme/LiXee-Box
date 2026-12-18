// ============================================================================
// Page Bornes OCPP (#ocpp) : bornes de recharge connectees a la box en
// OCPP 1.6J (la box est leur serveur central). API : /api/ocpp
// (components/ocpp, web_ocpp.cpp). Une borne inconnue attend l'approbation ;
// approuvee, elle devient un appareil IP (fiche, regles, Matter...).
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  var ST = {
    '-1': ['bg-light text-muted border', 'État inconnu'],
    0: ['bg-light text-muted border', 'Disponible'],
    1: ['bg-info text-dark', 'Véhicule branché'],
    2: ['bg-success', 'En charge'],
    3: ['bg-warning text-dark', 'En pause (borne)'],
    4: ['bg-warning text-dark', 'En pause (véhicule)'],
    5: ['bg-info text-dark', 'Charge terminée'],
    6: ['bg-light text-muted border', 'Réservée'],
    7: ['bg-secondary', 'Indisponible'],
    8: ['bg-danger', 'En défaut'],
    9: ['bg-light text-muted border', 'Déconnectée']
  };

  var data = null;
  var editing = {};          // bornes dont le panneau de reglage est ouvert
  var dragging = false;      // curseur de courant en cours

  function num(v, d) { return Number(v).toLocaleString('fr-FR', { maximumFractionDigits: d || 0 }); }
  function badge(cls, txt) { return '<span class="badge ' + cls + '">' + esc(txt) + '</span>'; }
  function tile(label, value) {
    return '<div class="col-6 col-md-3"><div class="p-2 px-3 rounded bg-body-tertiary h-100"><div class="small text-muted">' +
      label + '</div><div class="fw-semibold">' + value + '</div></div></div>';
  }

  // Adresse locale de la box (donnee par l'API) : la page peut etre ouverte par
  // l'URL distante, que la borne (reseau local, ws:// sans chiffrement) ne joint pas
  function wsUrl() {
    var host = (data && data.localIp) || location.hostname;
    return 'ws://' + host + ((data && data.wsPath) || '/ocpp/') + 'ID';
  }

  function chargerCard(c) {
    var id = esc(c.id);
    var ident = [c.vendor, c.model, c.serial ? 'n° ' + c.serial : '', c.fw ? 'micrologiciel ' + c.fw : '']
      .filter(Boolean).join(' · ');
    var conn = c.connected ? badge('bg-success', 'Connectée') : badge('bg-light text-muted border', 'Déconnectée');
    var st = ST[c.connected ? c.statusCode : 9] || ST['-1'];
    var head = '<div class="d-flex flex-wrap align-items-center gap-2 mb-2">' +
      '<span class="fw-semibold">' + esc(c.name || c.id) + '</span>' +
      '<span class="small text-muted">' + esc(ident || ('identifiant ' + c.id)) + '</span>' +
      '<span class="ms-auto"></span>' + conn + (c.approved && c.connected ? ' ' + badge(st[0], st[1]) : '') +
      (c.error ? ' ' + badge('bg-danger', c.error) : '') + '</div>';

    if (!c.approved) {
      return '<div class="card mb-3" style="border-style:dashed"><div class="card-body">' + head +
        '<div class="small text-muted mb-2">Une nouvelle borne s\'est présentée' + (c.ip ? ' depuis ' + esc(c.ip) : '') +
          '. Approuvez-la pour qu\'elle apparaisse dans vos appareils (fiche, historique, règles, Matter).</div>' +
        '<div class="d-flex flex-wrap gap-2">' +
          '<button type="button" class="btn btn-sm btn-primary oc-act" data-a="approve" data-id="' + id + '">Approuver</button>' +
          '<button type="button" class="btn btn-sm btn-outline-danger oc-act" data-a="reject" data-id="' + id + '">Refuser</button>' +
        '</div></div></div>';
    }

    var tiles = '';
    if (c.connected) {
      tiles = '<div class="row g-2 mb-2">' +
        tile('Puissance', c.power != null ? num(c.power) + ' W' : '–') +
        tile('Courant', c.current != null ? num(c.current, 1) + ' A' + (c.phases ? ' · ' + c.phases + ' phase' + (c.phases > 1 ? 's' : '') : '') : '–') +
        tile('Session', num((c.session || 0) / 1000, 1) + ' kWh' + (c.soc != null ? ' · ' + c.soc + ' %' : '')) +
        tile('Compteur', c.energy != null ? num(c.energy / 1000, 1) + ' kWh' : '–') +
      '</div>';
    }
    // Borne approuvee sans mot de passe : un autre poste du reseau local peut
    // se presenter sous son identifiant tant qu'elle est deconnectee
    var nopass = c.hasPass ? '' :
      '<div class="small text-warning-emphasis mb-2">Sans mot de passe OCPP, un autre appareil du réseau local peut se ' +
        'présenter sous l\'identifiant de cette borne quand elle est déconnectée. Réglez un mot de passe ici (Régler) ' +
        'et le même dans la borne.</div>';
    var lim = c.limit != null ? c.limit : (c.offered != null ? Math.round(c.offered) : 16);
    var ctrl = c.connected ?
      '<div class="d-flex flex-wrap align-items-center gap-2">' +
        '<span class="small text-muted">Courant max</span>' +
        '<input type="range" class="form-range oc-lim" min="6" max="32" step="1" value="' + Math.max(6, Math.min(32, lim)) +
          '" data-id="' + id + '" style="flex:1 1 180px;max-width:280px" aria-label="Courant max">' +
        '<span class="small fw-semibold oc-lim-v">' + Math.max(6, Math.min(32, lim)) + ' A</span>' +
        '<span class="ms-auto"></span>' +
        '<button type="button" class="btn btn-sm btn-outline-dark oc-act" data-a="' + (c.tx ? 'stop' : 'start') + '" data-id="' + id + '">' +
          (c.tx ? 'Arrêter la charge' : 'Démarrer la charge') + '</button>' +
        '<button type="button" class="btn btn-sm btn-outline-dark oc-edit" data-id="' + id + '">' + (editing[c.id] ? 'Fermer' : 'Régler') + '</button>' +
      '</div>' :
      '<div class="d-flex align-items-center gap-2"><span class="small text-muted">En attente de la connexion de la borne.</span>' +
        '<span class="ms-auto"></span><button type="button" class="btn btn-sm btn-outline-dark oc-edit" data-id="' + id + '">' +
        (editing[c.id] ? 'Fermer' : 'Régler') + '</button></div>';

    var panel = editing[c.id] ?
      '<div class="bg-body-tertiary rounded p-3 mt-2"><div class="row g-2">' +
        '<div class="col-md-5"><label class="form-label small text-muted mb-1">Nom</label>' +
          '<input type="text" maxlength="32" class="form-control form-control-sm oc-name" value="' + esc(c.name || '') + '"></div>' +
        '<div class="col-md-5"><label class="form-label small text-muted mb-1">Mot de passe OCPP' + (c.hasPass ? ' (défini)' : '') + '</label>' +
          '<input type="password" autocomplete="new-password" class="form-control form-control-sm oc-pass" placeholder="' +
          (c.hasPass ? 'inchangé' : 'aucun') + '"></div>' +
        '<div class="col-md-2 d-flex align-items-end"><button type="button" class="btn btn-sm btn-primary w-100 oc-save" data-id="' + id + '">Enregistrer</button></div>' +
      '</div>' +
      '<div class="small text-muted mt-2">Le mot de passe est celui saisi dans la borne (« Authorization key », OCPP Security Profile 1). ' +
        'Identifiant OCPP : <code>' + id + '</code>' + (c.ip ? ' · adresse ' + esc(c.ip) : '') + '.</div>' +
      '<div class="d-flex gap-2 mt-2">' +
        (c.connected ? '<button type="button" class="btn btn-sm btn-outline-secondary oc-act" data-a="reset" data-id="' + id + '">Redémarrer la borne</button>' : '') +
        '<button type="button" class="btn btn-sm btn-outline-danger oc-act ms-auto" data-a="delete" data-id="' + id + '">Retirer la borne</button>' +
      '</div></div>' : '';

    return '<div class="card mb-3"><div class="card-body">' + head + nopass + tiles + ctrl + panel + '</div></div>';
  }

  function render() {
    if (!data) return;
    $('#oc-off').toggle(!data.enabled);
    $('#oc-url').text(wsUrl());
    var list = data.chargers || [];
    var h = list.filter(function(c) { return !c.approved; }).map(chargerCard).join('') +
            list.filter(function(c) { return c.approved; }).map(chargerCard).join('');
    if (!list.length) {
      h = '<div class="text-muted small mb-3">Aucune borne pour l\'instant : réglez l\'adresse ci-dessus dans votre borne, elle apparaîtra ici.</div>';
    }
    $('#oc-list').html(h);
    var bl = data.blocked || [];
    $('#oc-blocked').html(bl.length ? '<div class="small text-muted">Bornes refusées : ' + bl.map(function(b) {
      return esc(b) + ' <a href="#" class="oc-act" data-a="unblock" data-id="' + esc(b) + '">réautoriser</a>';
    }).join(' · ') + '</div>' : '');
  }

  function load() {
    if (dragging || Object.keys(editing).some(function(k) { return editing[k]; })) return null;
    return $.ajax({ url: '/api/ocpp', dataType: 'json', cache: false, global: false }).done(function(d) {
      if (!$('#oc-list').length) return;
      data = d;
      render();
    }).fail(function(x) {
      $('#oc-list').html('<div class="text-danger small">' + A.apiErrorMsg(x, 'Lecture impossible') + '</div>');
    });
  }

  function post(body, quiet) {
    return A.postJSON('/api/ocpp', body).done(function(d) {
      data = d;
      render();
      if (!quiet) A.showAlert(esc(d.message || 'Fait'));
      if (body.action === 'approve' && A.refreshModules) A.refreshModules();
    }).fail(function(x) { A.showAlert(A.apiErrorMsg(x, 'Action impossible'), 'danger'); });
  }

  function bind() {
    var $c = $('#oc-root');
    $c.on('click', '.oc-act', function(e) {
      e.preventDefault();
      var a = $(this).data('a'), id = String($(this).data('id'));
      if (a === 'delete' && !window.confirm('Retirer la borne ' + id + ' ? Son appareil et son historique seront supprimés.')) return;
      if (a === 'reject' && !window.confirm('Refuser la borne ' + id + ' ? Elle ne pourra plus se connecter (réautorisable).')) return;
      if (a === 'delete') delete editing[id];
      post({ action: a, id: id });
    });
    $c.on('click', '.oc-edit', function() {
      var id = String($(this).data('id'));
      editing[id] = !editing[id];
      render();
    });
    $c.on('click', '.oc-save', function() {
      var id = String($(this).data('id')), $p = $(this).closest('.card');
      var body = { action: 'settings', id: id, name: $p.find('.oc-name').val() };
      var pw = $p.find('.oc-pass').val();
      if (pw) body.password = pw;
      editing[id] = false;
      post(body);
    });
    $c.on('input', '.oc-lim', function() {
      dragging = true;
      $(this).siblings('.oc-lim-v').text(this.value + ' A');
    });
    // Curseur relache sur sa valeur de depart : pas de "change", le
    // rafraichissement doit quand meme reprendre
    $c.on('pointerup blur', '.oc-lim', function() { setTimeout(function() { dragging = false; }, 0); });
    $c.on('change', '.oc-lim', function() {
      dragging = false;
      post({ action: 'limit', id: String($(this).data('id')), value: parseInt(this.value, 10) });
    });
    $c.on('click', '#oc-copy', function() {
      var t = wsUrl();
      if (navigator.clipboard) navigator.clipboard.writeText(t).then(function() { A.showAlert('Adresse copiée'); });
    });
  }

  function page() {
    data = null; editing = {}; dragging = false;
    A.setContent(
      '<div class="container py-4" id="oc-root">' +
        '<div class="d-flex flex-wrap align-items-center gap-2 mb-3"><h4 class="mb-0">Bornes de recharge (OCPP)</h4>' +
          '<span class="badge bg-info text-dark">Bêta</span></div>' +
        '<div class="alert alert-warning small" id="oc-off" style="display:none">Le module est arrêté : activez « Bornes OCPP » dans ' +
          '<a href="#configModules">Syst&egrave;me &rsaquo; Modules</a> (le module Appareils IP doit être actif).</div>' +
        '<div class="card mb-3"><div class="card-body">' +
          '<h6 class="mb-1">Brancher une borne</h6>' +
          '<div class="small text-muted mb-2">Dans le réglage OCPP de la borne (OCPP 1.6J), saisissez cette adresse en remplaçant « ID » par un nom de votre choix (lettres, chiffres, - _ .) :</div>' +
          '<div class="d-flex flex-wrap align-items-center gap-2"><code class="bg-body-tertiary rounded px-2 py-1" id="oc-url"></code>' +
            '<button type="button" class="btn btn-sm btn-outline-dark" id="oc-copy">Copier</button></div>' +
          '<div class="small text-muted mt-2">La borne doit être sur le même réseau que la box (ws://, sans chiffrement). ' +
            'go-e : app &gt; Internet &gt; OCPP. Une nouvelle borne attend votre approbation ci-dessous.</div>' +
        '</div></div>' +
        '<div id="oc-list"><div class="text-muted small">Chargement…</div></div>' +
        '<div id="oc-blocked"></div>' +
      '</div>');
    bind();
    load();
    A.pageInterval(load, 5000);
  }

  A.registerPage('ocpp', page);
})();
