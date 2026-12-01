// ============================================================================
// Page Config > Delestage (#configDelestage) : paliers ordonnes (prises,
// bornes OCPP, routeur solaire, thermostats), declenchement sur le filtre de
// coupure du Linky, rallumage et journal. API : GET /api/delestage,
// POST /api/delestage/config, POST /api/delestage/restore
// (components/delestage).
//
// Les reglages sont edites puis enregistres d'un bloc ; l'etat en direct est
// relu toutes les 5 s sans toucher aux reglages en cours d'edition.
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  var data = null;        // derniere reponse de /api/delestage
  var cfg = null;         // reglages en cours d'edition
  var dirty = false;
  var opts = { plugs: [], evse: [], zones: [], router: false };

  var TYPE_LABEL = { plug: 'Prise', evse: 'Borne', router: 'Routeur solaire', thermo: 'Thermostats' };
  var REASON = { linky: 'calcul du compteur', meter: 'signal du compteur', minute: 'moyenne 1 min' };

  function kva(va) { return (va / 1000).toLocaleString('fr-FR', { maximumFractionDigits: 1 }) + ' kVA'; }
  function kw(w) { return (w / 1000).toLocaleString('fr-FR', { maximumFractionDigits: 1 }) + ' kW'; }
  function clone(o) { return JSON.parse(JSON.stringify(o)); }
  function opt(v, label, sel) { return '<option value="' + esc(String(v)) + '"' + (sel ? ' selected' : '') + '>' + esc(label) + '</option>'; }
  function dateOf(epoch) {
    var d = new Date(epoch * 1000), p = function(n) { return (n < 10 ? '0' : '') + n; };
    return p(d.getDate()) + '/' + p(d.getMonth() + 1) + ' ' + p(d.getHours()) + ':' + p(d.getMinutes());
  }
  function dur(s) {
    var m = Math.max(1, Math.round(s / 60));
    return m >= 60 ? Math.floor(m / 60) + ' h ' + (m % 60) + ' min' : m + ' min';
  }

  function cfgOf(d) {
    return {
      trigger: d.trigger || 'linky', linkyPercent: d.linkyPercent || 90,
      anticipationPercent: d.anticipationPercent || 0,
      restoreMinutes: d.restoreMinutes != null ? d.restoreMinutes : 5,
      restorePercent: d.restorePercent || 80,
      tiers: (d.tiers || []).map(function(t) {
        return { type: t.type, ieee: t.ieee, id: t.id, amps: t.amps, mode: t.mode, zones: t.zones || [] };
      })
    };
  }
  function liveTier(i) { return (data && data.tiers && data.tiers[i]) || null; }

  function setDirty(on) {
    dirty = on;
    $('#dl-dirty').toggle(on);
  }

  // --------------------------------------------------------------------------
  // Etat
  // --------------------------------------------------------------------------
  function renderState() {
    var d = data;
    var badge = d.active ? ['bg-danger', 'Délestage en cours'] : (cfg.tiers.length ? ['bg-success', 'Protégé'] : ['bg-light text-muted border', 'Aucun palier']);
    $('#dl-state').attr('class', 'badge ' + badge[0]).text(badge[1]);
    var h = '';
    var pct = d.cutPercent, lim = d.linkyPercent || 90;
    if (pct != null) {
      var col = pct >= lim ? 'bg-danger' : (pct >= lim - 15 ? 'bg-warning' : 'bg-success');
      h += '<div class="d-flex justify-content-between small mb-1"><span>Charge vue par le compteur</span>' +
        '<span class="fw-semibold">' + pct + ' % de la coupure</span></div>' +
        '<div class="position-relative mb-1" style="height:8px;background:var(--bs-secondary-bg);border-radius:4px">' +
          '<div class="' + col + '" style="height:8px;border-radius:4px;width:' + Math.min(100, pct) + '%"></div>' +
          (d.trigger === 'linky' ? '<div title="Seuil du délestage" style="position:absolute;top:-3px;left:' + lim + '%;width:2px;height:14px;background:#d68910"></div>' : '') +
        '</div>' +
        '<div class="d-flex justify-content-between small text-muted">' +
          '<span>' + (d.subscribedVA ? 'Abonnement ' + kva(d.subscribedVA) : '') + '</span>' +
          '<span>' + (d.trigger === 'linky' ? 'délestage à ' + lim + ' % · ' : '') + (d.cutVA ? 'coupure du Linky ' + kva(d.cutVA) : '') + '</span></div>';
    } else if (d.minuteLoadPercent != null && d.minuteLoadPercent >= 0) {
      h += '<div class="small">Charge moyenne sur 1 minute : ' + d.minuteLoadPercent + ' % de l\'abonnement.</div>';
    } else {
      h += '<div class="small text-muted">' + (d.subscribedVA ? 'Pas de mesure du compteur en ce moment.'
        : 'Puissance souscrite inconnue : à saisir dans <a href="#configEnergy">Config Énergie</a>.') + '</div>';
    }
    if (d.active) {
      h += '<div class="alert alert-warning py-2 mt-2 mb-0 d-flex flex-wrap align-items-center gap-2">' +
        '<span>Depuis ' + esc(d.since || '?') + ' (' + esc(REASON[d.reason] || d.reason || '') + ') : ' +
        d.applied + ' palier' + (d.applied > 1 ? 's' : '') + ' appliqué' + (d.applied > 1 ? 's' : '') + '.</span>' +
        '<button type="button" class="btn btn-sm btn-warning ms-auto" id="dl-restore">Tout rallumer</button></div>';
    }
    var m = d.month || {};
    var last = (d.log || [])[0];
    h += '<div class="small text-muted mt-2">Ce mois : ' + (m.count || 0) + ' délestage' + (m.count > 1 ? 's' : '') +
      ', ' + (m.avoided || 0) + ' coupure' + (m.avoided > 1 ? 's' : '') + ' évitée' + (m.avoided > 1 ? 's' : '') + '.' +
      (last ? ' Dernier : ' + dateOf(last.start) + (last.end ? ', ' + dur(last.end - last.start) : ', en cours') + '.' : '') + '</div>';
    $('#dl-live').html(h);
  }

  // --------------------------------------------------------------------------
  // Paliers
  // --------------------------------------------------------------------------
  function zoneNames(z) {
    if (!z || !z.length) return 'toutes les zones';
    return z.map(function(uid) {
      var f = opts.zones.filter(function(x) { return x.uid === uid; })[0];
      return f ? f.name : '?';
    }).join(', ');
  }
  // Meme palier : meme type et meme cible (prise par IEEE, borne par identifiant)
  function sameTier(a, b) {
    if (a.type !== b.type) return false;
    if (a.type === 'plug') return a.ieee === b.ieee;
    if (a.type === 'evse') return a.id === b.id;
    if (a.type === 'thermo') return a.mode === b.mode && String(a.zones || []) === String(b.zones || []);
    return true;
  }
  function tierName(t, i) {
    var lv = liveTier(i);
    if (lv && sameTier(lv, t) && lv.name) return lv.name;
    if (t.type === 'plug') {
      var p = opts.plugs.filter(function(x) { return x.ieee === t.ieee; })[0];
      return p ? p.name : t.ieee;
    }
    if (t.type === 'evse') {
      var e = opts.evse.filter(function(x) { return x.id === t.id; })[0];
      return e ? e.name : t.id;
    }
    return TYPE_LABEL[t.type];
  }
  function actionSel(t, i) {
    if (t.type === 'plug') return '<span class="small text-muted">Couper</span>';
    if (t.type === 'router') return '<span class="small text-muted">Mettre en pause</span>';
    if (t.type === 'evse') {
      return '<select class="form-select form-select-sm dl-amps" data-i="' + i + '" style="width:auto">' +
        [6, 8, 10, 13, 16].map(function(a) { return opt(a, 'Réduire à ' + a + ' A', t.amps === a); }).join('') +
        opt(0, 'Suspendre la charge', t.amps === 0) + '</select>';
    }
    return '<select class="form-select form-select-sm dl-mode" data-i="' + i + '" style="width:auto">' +
      opt(1, 'Baisser de 1 °C', t.mode === 1) + opt(2, 'Baisser de 2 °C', t.mode === 2) + opt(3, 'Hors-gel', t.mode === 3) + '</select>';
  }
  function renderTiers() {
    var $l = $('#dl-tiers');
    if (!cfg.tiers.length) {
      $l.html('<li class="list-group-item text-muted small">Aucun palier : ajoutez les charges à délester, de la moins gênante à la plus gênante.</li>');
      return;
    }
    $l.html(cfg.tiers.map(function(t, i) {
      var lv = liveTier(i);
      var sub = t.type === 'thermo' ? zoneNames(t.zones) : (t.type === 'evse' ? 'OCPP' : '');
      var w = lv && lv.w != null && !dirty ? kw(lv.w) : '';
      var state = lv && lv.applied && !dirty ? '<span class="badge bg-danger">appliqué</span>' : '';
      var missing = t.type === 'plug' && lv && lv.known === false ? '<span class="badge bg-warning text-dark">absent</span>' : '';
      return '<li class="list-group-item d-flex flex-wrap align-items-center gap-2">' +
        '<span class="badge rounded-pill bg-secondary-subtle text-secondary-emphasis">' + (i + 1) + '</span>' +
        '<span class="flex-grow-1" style="min-width:140px"><span class="fw-semibold">' + esc(tierName(t, i)) + '</span>' +
          (sub ? ' <span class="small text-muted">· ' + esc(sub) + '</span>' : '') + ' ' + state + missing + '</span>' +
        actionSel(t, i) +
        '<span class="small text-muted text-end" style="width:64px">' + w + '</span>' +
        '<span class="btn-group btn-group-sm">' +
          '<button type="button" class="btn btn-outline-secondary dl-up" data-i="' + i + '" title="Monter"' + (i ? '' : ' disabled') + '>↑</button>' +
          '<button type="button" class="btn btn-outline-secondary dl-down" data-i="' + i + '" title="Descendre"' + (i < cfg.tiers.length - 1 ? '' : ' disabled') + '>↓</button>' +
          '<button type="button" class="btn btn-outline-danger dl-del" data-i="' + i + '" title="Retirer">✕</button>' +
        '</span></li>';
    }).join(''));
  }

  // --------------------------------------------------------------------------
  // Declenchement et rallumage
  // --------------------------------------------------------------------------
  function renderSettings() {
    function radio(v, label, extra) {
      return '<div class="form-check mb-1"><input class="form-check-input dl-trig" type="radio" name="dl-trig" id="dl-trig-' + v + '" value="' + v + '"' +
        (cfg.trigger === v ? ' checked' : '') + '><label class="form-check-label" for="dl-trig-' + v + '">' + label + '</label>' + (extra || '') + '</div>';
    }
    $('#dl-settings').html(
      radio('linky', 'Avant que le compteur coupe <span class="badge bg-primary-subtle text-primary-emphasis">recommandé</span>',
        '<div class="small text-muted mb-2">La box suit le même calcul que le Linky et déleste à ' +
        '<input type="number" class="form-control form-control-sm d-inline-block dl-num" data-k="linkyPercent" min="50" max="100" style="width:70px" value="' + cfg.linkyPercent + '">' +
        ' % de son seuil de coupure. Le Linky ne coupe qu\'au-delà de 1,3 fois l\'abonnement tenu plusieurs minutes : un pic de quelques secondes ne déclenche rien. ' +
        'Sans mesure de la box, le signal du compteur prend le relais.</div>') +
      radio('meter', 'Seulement sur signal du compteur (ADPS, STGE)') +
      radio('minute', 'Dès que la moyenne sur 1 minute atteint ' +
        '<input type="number" class="form-control form-control-sm d-inline-block dl-num" data-k="anticipationPercent" min="0" max="100" style="width:70px" value="' + cfg.anticipationPercent + '">' +
        ' % de l\'abonnement') +
      '<hr class="my-2"><div class="small">Rallumer un palier après ' +
        '<input type="number" class="form-control form-control-sm d-inline-block dl-num" data-k="restoreMinutes" min="0" max="240" style="width:70px" value="' + cfg.restoreMinutes + '">' +
        ' min sous ' +
        '<input type="number" class="form-control form-control-sm d-inline-block dl-num" data-k="restorePercent" min="10" max="100" style="width:70px" value="' + cfg.restorePercent + '">' +
        ' % de l\'abonnement (0 min : jamais).</div>' +
      '<div class="small text-muted">Dans l\'ordre inverse des paliers, un à la fois. Une prise éteinte avant le délestage reste éteinte ; ' +
        'la consigne des thermostats et la limite des bornes reprennent leur valeur réglée.</div>');
  }

  function renderLog() {
    var log = (data && data.log) || [];
    if (!log.length) { $('#dl-log').html('<div class="small text-muted">Aucun délestage pour l\'instant.</div>'); return; }
    $('#dl-log').html('<div class="table-responsive"><table class="table table-sm small mb-0"><tbody>' + log.slice(0, 15).map(function(l) {
      var tag = l.avoided ? '<span class="badge bg-success-subtle text-success-emphasis">coupure évitée</span>'
        : (l.meterSignal ? '<span class="badge bg-light text-muted border">signal compteur</span>' : '');
      return '<tr><td class="text-nowrap">' + dateOf(l.start) + '</td>' +
        '<td class="text-nowrap">' + (l.end ? dur(l.end - l.start) : 'en cours') + '</td>' +
        '<td>' + (l.tiers > 1 ? 'Paliers 1 à ' + l.tiers : 'Palier 1') + ' · ' + esc(REASON[l.reason] || l.reason) + '</td>' +
        '<td class="text-end">' + tag + '</td></tr>';
    }).join('') + '</tbody></table></div>');
  }

  function renderAll() { renderState(); renderTiers(); renderSettings(); renderLog(); }

  // --------------------------------------------------------------------------
  // Chargement, enregistrement
  // --------------------------------------------------------------------------
  function getJSON(url) {
    var d = $.Deferred();
    $.ajax({ url: url, dataType: 'json', cache: false, global: false }).done(function(r) { d.resolve(r); }).fail(function() { d.resolve(null); });
    return d.promise();
  }
  function loadOptions() {
    // Ouverture directe (F5) : attendre la liste des modules (bornes, routeur)
    var ready = A.modulesReady ? A.modulesReady() : $.when();
    return ready.then(function() { return loadOptionsNow(); });
  }
  function loadOptionsNow() {
    var mods = A.modules() || {};
    return $.when(getJSON('/api/zigbee/devices'), getJSON('/api/ip/devices'),
                  mods.ocpp ? getJSON('/api/ocpp') : null, getJSON('/api/thermostats')).done(function(zb, ipr, oc, th) {
      var plugs = (zb || []).filter(function(d) { return d && d.onoff; }).map(function(d) {
        return { ieee: String(d.ieee).toUpperCase(), name: d.alias || d.model || d.ieee, kind: 'zigbee' };
      });
      ((ipr && ipr.devices) || []).forEach(function(d) {
        if (d.onoff) plugs.push({ ieee: String(d.id).toUpperCase(), name: d.alias || d.label || d.model || d.id, kind: 'ip' });
      });
      opts.plugs = plugs;
      opts.evse = ((oc && oc.chargers) || []).filter(function(c) { return c.approved; })
        .map(function(c) { return { id: c.id, name: c.name || c.id }; });
      opts.zones = (Array.isArray(th) ? th : []).filter(function(z) { return z.uid; })
        .map(function(z) { return { uid: z.uid, name: z.name }; });
      opts.router = !!mods.router;
    });
  }
  function load() {
    return $.ajax({ url: '/api/delestage', dataType: 'json', cache: false, global: false }).done(function(d) {
      data = d || {};
      if (!cfg || !dirty) { cfg = cfgOf(data); renderAll(); }
      else { renderState(); renderLog(); }
    }).fail(function(xhr) {
      if (!cfg) $('#dl-live').html('<span class="text-danger">' + A.apiErrorMsg(xhr, 'Lecture impossible') + '</span>');
    });
  }
  function save() {
    A.postJSON('/api/delestage/config', cfg).done(function() {
      A.showAlert('Délestage enregistré');
      setDirty(false);
      load();
    }).fail(function(xhr) { A.showAlert(A.apiErrorMsg(xhr), 'danger'); });
  }

  // Ajout : prises, bornes, routeur, thermostats (zones)
  function addPicker() {
    if (cfg.tiers.length >= 12) { A.showAlert('12 paliers au plus', 'warning'); return; }
    var used = function(type, key, v) { return cfg.tiers.some(function(t) { return t.type === type && t[key] === v; }); };
    var plugs = opts.plugs.filter(function(p) { return !used('plug', 'ieee', p.ieee); });
    var evse = opts.evse.filter(function(e) { return !used('evse', 'id', e.id); });
    var h = '';
    if (evse.length) h += '<optgroup label="Bornes de recharge (OCPP)">' + evse.map(function(e) { return opt('evse:' + e.id, e.name, false); }).join('') + '</optgroup>';
    if (opts.router && !cfg.tiers.some(function(t) { return t.type === 'router'; })) h += '<optgroup label="Routeur solaire">' + opt('router:', 'Routeur solaire (mise en pause)', false) + '</optgroup>';
    if (opts.zones.length) {
      h += '<optgroup label="Thermostats">' + opt('thermo:', 'Toutes les zones', false) +
        opts.zones.map(function(z) { return opt('thermo:' + z.uid, 'Zone ' + z.name, false); }).join('') + '</optgroup>';
    }
    ['zigbee', 'ip'].forEach(function(k) {
      var g = plugs.filter(function(p) { return p.kind === k; });
      if (g.length) h += '<optgroup label="' + (k === 'zigbee' ? 'Prises Zigbee' : 'Prises IP') + '">' +
        g.map(function(p) { return opt('plug:' + p.ieee, p.name, false); }).join('') + '</optgroup>';
    });
    if (!h) { A.showAlert('Aucune autre charge disponible (prise, borne OCPP, routeur ou thermostat)', 'warning'); return; }
    $('#dl-pick').html(
      '<div class="d-flex flex-wrap align-items-center gap-2 bg-body-tertiary rounded p-2 mb-2">' +
        '<select class="form-select form-select-sm" id="dl-pick-sel" style="flex:1 1 240px;max-width:420px">' +
          opt('', 'Choisir la charge à délester…', true) + h + '</select>' +
        '<button type="button" class="btn btn-sm btn-primary" id="dl-pick-ok">Ajouter</button>' +
        '<button type="button" class="btn btn-sm btn-outline-secondary" id="dl-pick-no">Annuler</button>' +
      '</div>').show();
  }

  function bind() {
    var $c = $('#dl-root');
    $c.on('click', '#dl-add', addPicker);
    $c.on('click', '#dl-pick-no', function() { $('#dl-pick').empty().hide(); });
    $c.on('click', '#dl-pick-ok', function() {
      var v = $('#dl-pick-sel').val();
      if (!v) { A.showAlert('Choisissez la charge', 'warning'); return; }
      var k = v.indexOf(':'), type = v.slice(0, k), ref = v.slice(k + 1);
      var t = { type: type };
      if (type === 'plug') t.ieee = ref;
      if (type === 'evse') { t.id = ref; t.amps = 6; }
      if (type === 'thermo') { t.mode = 1; t.zones = ref ? [Number(ref)] : []; }
      // Ordre propose : borne, routeur, thermostats, puis prises
      var rank = { evse: 0, router: 1, thermo: 2, plug: 3 };
      var at = cfg.tiers.length;
      while (at > 0 && rank[cfg.tiers[at - 1].type] > rank[type]) at--;
      cfg.tiers.splice(at, 0, t);
      $('#dl-pick').empty().hide();
      setDirty(true);
      renderTiers();
      renderState();
    });
    $c.on('click', '.dl-up, .dl-down', function() {
      var i = Number($(this).data('i')), j = $(this).hasClass('dl-up') ? i - 1 : i + 1;
      if (j < 0 || j >= cfg.tiers.length) return;
      var x = cfg.tiers[i]; cfg.tiers[i] = cfg.tiers[j]; cfg.tiers[j] = x;
      setDirty(true);
      renderTiers();
    });
    $c.on('click', '.dl-del', function() {
      cfg.tiers.splice(Number($(this).data('i')), 1);
      setDirty(true);
      renderTiers();
      renderState();
    });
    $c.on('change', '.dl-amps', function() { cfg.tiers[Number($(this).data('i'))].amps = Number(this.value); setDirty(true); });
    $c.on('change', '.dl-mode', function() { cfg.tiers[Number($(this).data('i'))].mode = Number(this.value); setDirty(true); });
    $c.on('change', '.dl-trig', function() { cfg.trigger = this.value; setDirty(true); });
    $c.on('input', '.dl-num', function() { cfg[$(this).data('k')] = parseInt(this.value, 10) || 0; setDirty(true); });
    $c.on('click', '#dl-save', save);
    $c.on('click', '#dl-cancel', function() { setDirty(false); cfg = cfgOf(data); renderAll(); });
    $c.on('click', '#dl-restore', function() {
      A.postJSON('/api/delestage/restore', {}).done(function() {
        A.showAlert('Rallumage demandé');
        setTimeout(load, 2000);
      }).fail(function(xhr) { A.showAlert(A.apiErrorMsg(xhr), 'danger'); });
    });
  }

  function page() {
    data = null; cfg = null; dirty = false;
    A.setContent(
      '<div class="container py-3" id="dl-root">' +
        '<div class="d-flex flex-wrap align-items-center gap-2 mb-3">' +
          '<h4 class="mb-0">Config Délestage</h4>' +
          '<span class="badge bg-info text-dark">Bêta</span>' +
          '<span id="dl-state" class="badge bg-light text-muted border">…</span>' +
        '</div>' +
        '<div class="card mb-3"><div class="card-body"><h6 class="mb-2">État</h6><div id="dl-live" class="small text-muted">Chargement…</div></div></div>' +
        '<div class="card mb-3"><div class="card-body">' +
          '<div class="d-flex align-items-center gap-2 mb-1"><h6 class="mb-0">Ordre de délestage</h6>' +
            '<button type="button" class="btn btn-sm btn-outline-dark ms-auto" id="dl-add">Ajouter une charge</button></div>' +
          '<div class="small text-muted mb-2">Du moins gênant au plus gênant : un palier à la fois, le suivant 30 s plus tard si la charge reste trop haute.</div>' +
          '<div id="dl-pick" style="display:none"></div>' +
          '<ul class="list-group list-group-flush" id="dl-tiers"></ul>' +
        '</div></div>' +
        '<div class="card mb-3"><div class="card-body"><h6 class="mb-2">Déclenchement et rallumage</h6><div id="dl-settings"></div></div></div>' +
        '<div class="d-flex align-items-center gap-2 mb-3">' +
          '<span class="small text-warning-emphasis" id="dl-dirty" style="display:none">Modifications non enregistrées</span>' +
          '<button type="button" class="btn btn-sm btn-outline-secondary ms-auto" id="dl-cancel">Annuler</button>' +
          '<button type="button" class="btn btn-sm btn-outline-primary" id="dl-save">Enregistrer</button>' +
        '</div>' +
        '<div class="card mb-3"><div class="card-body"><h6 class="mb-2">Journal</h6><div id="dl-log"></div></div></div>' +
      '</div>');
    bind();
    loadOptions().always(function() { load(); });
    A.pageInterval(load, 5000);
  }

  A.registerPage('configDelestage', page);
})();
