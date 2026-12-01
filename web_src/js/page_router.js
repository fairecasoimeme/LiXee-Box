// ============================================================================
// Page Routeur solaire (#router) : charges marche / arret allumees sur le
// surplus du Linky, par priorite. API : /api/router (components/solar_router).
//
// Les reglages sont edites sur la page puis enregistres d'un bloc ; l'etat en
// direct est relu toutes les 5 s sans toucher aux reglages en cours d'edition.
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  // Icone soleil du catalogue de paquets (page_modules.js), meme dessin
  var SUN = '<svg xmlns="http://www.w3.org/2000/svg" width="22" height="22" fill="currentColor" viewBox="0 0 16 16">' +
    '<path d="M8 11a3 3 0 1 1 0-6 3 3 0 0 1 0 6m0 1a4 4 0 1 0 0-8 4 4 0 0 0 0 8M8 0a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-1 0v-2A.5.5 0 0 1 8 0m0 13a.5.5 0 0 1 .5.5v2a.5.5 0 0 1-1 0v-2A.5.5 0 0 1 8 13m8-5a.5.5 0 0 1-.5.5h-2a.5.5 0 0 1 0-1h2a.5.5 0 0 1 .5.5M3 8a.5.5 0 0 1-.5.5h-2a.5.5 0 0 1 0-1h2A.5.5 0 0 1 3 8"/></svg>';

  var MODES = { 0: 'historique monophasé', 1: 'standard monophasé', 2: 'historique triphasé',
                3: 'standard triphasé', 5: 'standard producteur', 7: 'standard producteur triphasé' };
  var ST = {
    on:        ['bg-success', 'Allumée'],
    wait:      ['bg-warning text-dark', 'Surplus en cours de confirmation'],
    forced:    ['bg-info text-dark', 'Complément heures creuses'],
    manual:    ['bg-secondary', 'Pause (action manuelle)'],
    satisfied: ['bg-success-subtle text-success-emphasis border', 'Satisfaite'],
    window:    ['bg-light text-muted border', 'Hors plage horaire'],
    minoff:    ['bg-light text-muted border', 'Repos minimal'],
    missing:   ['bg-danger', 'Appareil absent'],
    delestage: ['bg-danger', 'Délestage'],
    off:       ['bg-light text-muted border', 'Éteinte']
  };

  var data = null;        // derniere reponse
  var cfg = null;         // reglages en cours d'edition
  var dirty = false;
  var open = {};          // charges dont le panneau de reglage est ouvert (index)

  function w(n) { return Math.round(n).toLocaleString('fr-FR') + ' W'; }
  function dur(s) {
    s = Math.max(0, Math.round(s / 60));
    var h = Math.floor(s / 60), m = s % 60;
    return h ? h + ' h' + (m ? ' ' + (m < 10 ? '0' : '') + m : '') : m + ' min';
  }
  function kwh(wh) { return (wh / 1000).toLocaleString('fr-FR', { maximumFractionDigits: 1 }) + ' kWh'; }

  function clone(o) { return JSON.parse(JSON.stringify(o)); }
  function cfgOf(d) {
    return {
      enabled: d.enabled, margin: d.margin, onDelay: d.onDelay, offDelay: d.offDelay,
      manualPause: d.manualPause, dayEnd: d.dayEnd,
      charger: { ieee: (d.charger && d.charger.ieee) || '', enabled: !!(d.charger && d.charger.enabled) },
      loads: (d.loads || []).map(function(l) {
        return { ieee: l.ieee, name: l.name, power: l.power, minOn: l.minOn, minOff: l.minOff,
                 from: l.from, to: l.to, goal: l.goal, hc: l.hc };
      })
    };
  }
  function liveLoad(ieee) {
    return ((data && data.loads) || []).filter(function(l) { return l.ieee === ieee; })[0] || null;
  }
  function candidate(ieee) {
    return ((data && data.candidates) || []).filter(function(c) { return c.ieee === ieee; })[0] || null;
  }

  // --------------------------------------------------------------------------
  // Etat en direct
  // --------------------------------------------------------------------------

  function metric(label, value, sub, cls) {
    return '<div class="col-6 col-md-3"><div class="p-3 rounded bg-body-tertiary h-100">' +
      '<div class="small text-muted">' + label + '</div>' +
      '<div class="fs-4 fw-semibold ' + (cls || '') + '">' + value + '</div>' +
      '<div class="small text-muted">' + sub + '</div></div></div>';
  }

  function renderLive() {
    var lv = data.live || {};
    var h;
    if (!lv.ok) {
      h = metric('Réseau', '–', 'pas de mesure du Linky');
    } else {
      var inj = lv.net < 0;
      var how = lv.exact ? 'injection lue' : (inj ? 'injection estimée' : 'soutirage');
      h = metric('Réseau', (inj ? '−' : '+') + w(Math.abs(lv.net)), esc(how + ' · Linky ' + (MODES[lv.mode] || '')),
                 inj ? 'text-success' : '');
    }
    h += metric('Surplus disponible', w(lv.surplus || 0), 'injection + charges routées');
    h += metric('Charges routées', w(lv.routed || 0), (lv.routedOn || 0) + ' allumée' + (lv.routedOn > 1 ? 's' : '') + ' sur le surplus');
    h += metric('Routé aujourd\'hui', kwh(lv.todayWh || 0),
                lv.todayEur ? '≈ ' + lv.todayEur.toLocaleString('fr-FR', { minimumFractionDigits: 2 }) + ' € évités' : 'depuis ' + esc(data.dayEnd || ''));
    $('#rt-live').html(h);
    var note = esc(lv.reason || '');
    if (lv.hc) note += ' · heures creuses';
    if (lv.simulation) note = '<span class="badge bg-warning text-dark me-1">Simulation ' + dur(lv.simulation) + '</span>' + note;
    $('#rt-reason').html(note);
    var st = !data.enabled ? ['bg-light text-muted border', 'Arrêté'] :
             lv.delestage ? ['bg-danger', 'Délestage'] : !lv.ok ? ['bg-warning text-dark', 'Sans mesure'] : ['bg-success', 'Actif'];
    $('#rt-state').attr('class', 'badge ' + st[0]).text(st[1]);
  }

  // --------------------------------------------------------------------------
  // Charges
  // --------------------------------------------------------------------------

  function powerText(c, l) {
    if (c.power > 0) return w(c.power) + ' saisis';
    if (l && l.learned > 0) return w(l.learned) + (l.metering ? ' mesurés' : ' estimés par le Linky');
    if (l && l.metering) return 'puissance à mesurer (1 000 W en attendant)';
    return 'puissance à estimer au premier allumage (1 000 W en attendant), ou à saisir';
  }

  function statusBadge(l) {
    if (!l) return '<span class="badge bg-light text-muted border">Nouvelle</span>';
    var s = ST[l.st] || ST.off, txt = s[1];
    if (l.st === 'on' && l.since >= 0) txt += ' · ' + dur(l.since);
    if (l.st === 'manual' && l.manualLeft) txt += ' · ' + dur(l.manualLeft);
    var h = '<span class="badge ' + s[0] + '">' + esc(txt) + '</span>';
    // L'appareil n'a pas suivi la derniere commande : laisse un moment
    if (l.unconfirmed) h += " <span class=\"badge bg-warning text-dark\" title=\"L'appareil n'a pas confirmé la dernière commande\">Sans confirmation" +
      (l.blockedLeft ? ' · ' + esc(dur(l.blockedLeft)) : '') + '</span>';
    return h;
  }

  function progress(c, l) {
    var run = l ? l.run : 0;
    var txt, pct = 0;
    if (c.goal > 0) {
      pct = Math.min(100, Math.round(run * 100 / (c.goal * 60)));
      txt = dur(run) + ' / ' + dur(c.goal * 60) + (c.hc && run < c.goal * 60 ? ' · reste en HC' : '');
    } else {
      txt = dur(run) + ' aujourd\'hui';
    }
    if (l && l.wh) txt += ' · ' + kwh(l.wh);
    return '<div class="small text-muted mb-1">' + esc(txt) + '</div>' +
      '<div class="progress" style="height:6px"><div class="progress-bar bg-success" style="width:' + pct + '%"></div></div>';
  }

  function opt(v, label, sel) { return '<option value="' + esc(String(v)) + '"' + (sel ? ' selected' : '') + '>' + esc(label) + '</option>'; }

  function panel(i, c) {
    var cands = (data.candidates || []).filter(function(x) {
      return x.ieee === c.ieee || !cfg.loads.some(function(o) { return o.ieee === x.ieee; });
    });
    var devs = cands.map(function(x) {
      return opt(x.ieee, x.name + (x.kind === 'ip' ? ' (IP)' : ' (Zigbee)') + (x.metering ? ' · mesure' : ''), x.ieee === c.ieee);
    }).join('');
    if (!cands.length) devs = opt('', 'Aucun appareil marche / arrêt disponible', true);
    var mins = [0, 1, 2, 5, 10, 15, 20, 30, 45, 60, 90, 120];
    function minSel(k, v) {
      return '<select class="form-select form-select-sm rt-f" data-k="' + k + '">' + mins.map(function(m) {
        return opt(m, m ? dur(m * 60) : 'Aucune', m === v);
      }).join('') + (mins.indexOf(v) < 0 ? opt(v, dur(v * 60), true) : '') + '</select>';
    }
    var goals = [0, 30, 60, 90, 120, 180, 240, 300, 360, 480];
    var goalSel = '<select class="form-select form-select-sm rt-f" data-k="goal">' + goals.map(function(m) {
      return opt(m, m ? dur(m * 60) : 'Aucun', m === c.goal);
    }).join('') + (goals.indexOf(c.goal) < 0 ? opt(c.goal, dur(c.goal * 60), true) : '') + '</select>';
    return '<div class="rt-panel bg-body-tertiary rounded p-3 mt-2" data-i="' + i + '">' +
      '<div class="row g-2">' +
        '<div class="col-md-6"><label class="form-label small text-muted mb-1">Appareil</label>' +
          '<select class="form-select form-select-sm rt-f" data-k="ieee">' + devs + '</select></div>' +
        '<div class="col-md-6"><label class="form-label small text-muted mb-1">Nom affiché</label>' +
          '<input type="text" maxlength="32" class="form-control form-control-sm rt-f" data-k="name" value="' + esc(c.name || '') + '" placeholder="Chauffe-eau"></div>' +
        '<div class="col-6 col-md-3"><label class="form-label small text-muted mb-1">Puissance (W)</label>' +
          '<input type="number" min="0" max="20000" step="10" class="form-control form-control-sm rt-f" data-k="power" value="' + (c.power || '') + '" placeholder="mesurée"></div>' +
        '<div class="col-6 col-md-3"><label class="form-label small text-muted mb-1">Allumée au moins</label>' + minSel('minOn', c.minOn) + '</div>' +
        '<div class="col-6 col-md-3"><label class="form-label small text-muted mb-1">Éteinte au moins</label>' + minSel('minOff', c.minOff) + '</div>' +
        '<div class="col-6 col-md-3"><label class="form-label small text-muted mb-1">Objectif journalier</label>' + goalSel + '</div>' +
        '<div class="col-6 col-md-3"><label class="form-label small text-muted mb-1">Autorisée de</label>' +
          '<input type="time" class="form-control form-control-sm rt-f" data-k="from" value="' + esc(c.from || '') + '"></div>' +
        '<div class="col-6 col-md-3"><label class="form-label small text-muted mb-1">à</label>' +
          '<input type="time" class="form-control form-control-sm rt-f" data-k="to" value="' + esc(c.to || '') + '"></div>' +
        '<div class="col-md-6 d-flex align-items-end"><div class="small text-muted">Plage vide : toute la journée. ' +
          'Puissance vide : mesurée par la prise si elle mesure.</div></div>' +
      '</div>' +
      '<div class="d-flex flex-wrap align-items-center gap-3 mt-2">' +
        '<div class="form-check m-0"><input class="form-check-input rt-f" type="checkbox" data-k="hc" id="rt-hc-' + i + '"' + (c.hc ? ' checked' : '') + '>' +
          '<label class="form-check-label small" for="rt-hc-' + i + '">Compléter en heures creuses si l\'objectif n\'est pas atteint</label></div>' +
        '<button type="button" class="btn btn-sm btn-outline-danger ms-auto rt-del" data-i="' + i + '">Retirer</button>' +
      '</div></div>';
  }

  function renderLoads() {
    var h = '';
    cfg.loads.forEach(function(c, i) {
      var l = liveLoad(c.ieee), cand = candidate(c.ieee);
      var dev = l ? l.device : (cand ? cand.name : c.ieee);
      var kind = (l ? l.kind : (cand ? cand.kind : '')) === 'ip' ? 'IP' : 'Zigbee';
      h += '<li class="list-group-item" data-i="' + i + '">' +
        '<div class="d-flex flex-wrap align-items-center gap-3">' +
          '<span class="fw-semibold text-muted" style="width:1.2em">' + (i + 1) + '</span>' +
          '<div style="flex:1 1 200px;min-width:0"><div class="fw-semibold text-truncate">' + esc(c.name || dev) + '</div>' +
            '<div class="small text-muted text-truncate">' + esc(dev + ' · ' + kind + ' · ' + powerText(c, l)) + '</div></div>' +
          '<div style="flex:0 0 auto">' + statusBadge(l) + '</div>' +
          '<div style="flex:1 1 160px;min-width:140px">' + progress(c, l) + '</div>' +
          '<div class="btn-group btn-group-sm">' +
            '<button type="button" class="btn btn-outline-secondary rt-up" data-i="' + i + '"' + (i ? '' : ' disabled') + ' aria-label="Monter">↑</button>' +
            '<button type="button" class="btn btn-outline-secondary rt-down" data-i="' + i + '"' + (i < cfg.loads.length - 1 ? '' : ' disabled') + ' aria-label="Descendre">↓</button>' +
          '</div>' +
          '<button type="button" class="btn btn-sm btn-outline-dark rt-edit" data-i="' + i + '">' + (open[i] ? 'Fermer' : 'Régler') + '</button>' +
        '</div>' + (open[i] ? panel(i, c) : '') + '</li>';
    });
    if (!cfg.loads.length) {
      h = '<li class="list-group-item text-muted small">Aucune charge : ajoutez une prise ou un relais (Zigbee ou IP) qui sera allumé quand vous injectez.</li>';
    }
    $('#rt-loads').html(h);
  }

  function renderSettings() {
    function sel(k, vals, unit) {
      var v = cfg[k];
      return '<select class="form-select form-select-sm rt-g" data-k="' + k + '">' + vals.map(function(x) {
        return opt(x, x + ' ' + unit, x === v);
      }).join('') + (vals.indexOf(v) < 0 ? opt(v, v + ' ' + unit, true) : '') + '</select>';
    }
    $('#rt-settings').html(
      '<div class="row g-2">' +
        '<div class="col-6 col-md"><label class="form-label small text-muted mb-1">Marge de sécurité</label>' + sel('margin', [0, 50, 100, 150, 200, 300, 500], 'W') + '</div>' +
        '<div class="col-6 col-md"><label class="form-label small text-muted mb-1">Surplus stable avant d\'allumer</label>' + sel('onDelay', [15, 30, 60, 90, 120, 180, 300], 's') + '</div>' +
        '<div class="col-6 col-md"><label class="form-label small text-muted mb-1">Soutirage avant de couper</label>' + sel('offDelay', [10, 20, 30, 60, 90, 120], 's') + '</div>' +
        '<div class="col-6 col-md"><label class="form-label small text-muted mb-1">Pause après une action manuelle</label>' + sel('manualPause', [0, 15, 30, 60, 120, 240], 'min') + '</div>' +
        '<div class="col-6 col-md"><label class="form-label small text-muted mb-1">Fin de journée</label>' +
          '<input type="time" class="form-control form-control-sm rt-g" data-k="dayEnd" value="' + esc(cfg.dayEnd || '07:00') + '"></div>' +
      '</div>' +
      '<div class="small text-muted mt-2">Injection : lue en Linky standard producteur ; sinon estimée quand la puissance soutirée est à 0 ' +
        '(tension × courant en standard, 200 V × courant en historique, donc par paliers d\'environ 200 W). ' +
        'Le complément en heures creuses se fait la nuit (de 18 h à la fin de journée), le temps qui manque à l\'objectif. ' +
        'Le délestage reste prioritaire : en dépassement, le routeur coupe ses charges.</div>');
    $('#rt-enabled').prop('checked', !!cfg.enabled);
  }

  function setDirty(v) {
    dirty = v;
    $('#rt-save').toggleClass('btn-primary', v).toggleClass('btn-outline-primary', !v);
    $('#rt-dirty').toggle(v);
  }

  // --------------------------------------------------------------------------
  // Borne de recharge (go-e) : surplus regle par la borne
  // --------------------------------------------------------------------------

  var CAR = { 1: 'Non branché', 2: 'En charge', 3: 'Branché, en attente', 4: 'Charge terminée', 5: 'Erreur' };

  function tile(label, id) {
    return '<div class="col-6 col-md"><div class="p-2 px-3 rounded bg-body-tertiary h-100"><div class="small text-muted">' + label +
      '</div><div class="fw-semibold" id="' + id + '">–</div></div></div>';
  }

  function renderCharger() {
    var chs = (data && data.chargers) || [];
    var c = cfg.charger || { ieee: '', enabled: false };
    if (!chs.length && !c.ieee) { $('#rt-charger').html(''); return; }
    var opts = (c.ieee ? '' : opt('', 'Choisir une borne', true)) + chs.map(function(x) {
      return opt(x.ieee, x.name + ' (go-e, IP)', x.ieee === c.ieee);
    }).join('');
    if (c.ieee && !chs.some(function(x) { return x.ieee === c.ieee; })) opts = opt(c.ieee, c.ieee + ' (absente)', true) + opts;
    $('#rt-charger').html(
      '<div class="card mb-3"><div class="card-body">' +
        '<div class="d-flex flex-wrap align-items-center gap-2 mb-1"><h6 class="mb-0">Borne de recharge</h6>' +
          '<span id="rt-chg-state" class="badge bg-light text-muted border">…</span>' +
          '<div class="form-check form-switch ms-auto m-0"><input class="form-check-input" type="checkbox" role="switch" id="rt-chg-on"' +
            (c.enabled ? ' checked' : '') + '><label class="form-check-label small" for="rt-chg-on">Charger sur le surplus</label></div></div>' +
        '<div class="small text-muted mb-2">La borne règle elle-même son courant d\'après la puissance réseau que la box lui envoie toutes les 5 s. ' +
          'Elle passe avant les charges marche / arrêt.</div>' +
        '<div class="row g-2 align-items-end">' +
          '<div class="col-12 col-md-4"><label class="form-label small text-muted mb-1" for="rt-chg-sel">Borne</label>' +
            '<select class="form-select form-select-sm" id="rt-chg-sel">' + opts + '</select></div>' +
          tile('Véhicule', 'rt-chg-car') + tile('Puissance', 'rt-chg-pw') + tile('Dernier envoi', 'rt-chg-push') +
        '</div>' +
        '<div class="small text-muted mt-2">Bornes possibles : go-e (Gemini, HOME, Pro) ajoutées dans <a href="#ipDevices">Appareils IP</a>. ' +
          'Les autres bornes passeront par la passerelle OCPP.</div>' +
      '</div></div>');
    renderChargerLive();
  }

  /** Mesures de la borne seules (rafraichies toutes les 5 s sans toucher au choix en cours). */
  function renderChargerLive() {
    if (!$('#rt-chg-state').length || !cfg) return;
    var c = (data && data.charger) || {}, k = cfg.charger || {};
    var same = k.ieee && c.ieee === k.ieee;
    var st = !k.enabled || !k.ieee ? ['bg-light text-muted border', 'Arrêté'] :
             !data.enabled ? ['bg-light text-muted border', 'Routeur arrêté'] :
             !same ? ['bg-light text-muted border', 'À enregistrer'] :
             !c.present ? ['bg-danger', 'Borne absente'] :
             !c.online ? ['bg-warning text-dark', 'Hors ligne'] :
             !c.pushOk ? ['bg-warning text-dark', 'Sans mesure'] : ['bg-success', 'Surplus actif'];
    $('#rt-chg-state').attr('class', 'badge ' + st[0]).text(st[1]);
    $('#rt-chg-car').text(same && c.car != null ? (CAR[c.car] || '–') : '–');
    $('#rt-chg-pw').text(same && c.power != null ? w(c.power) + (c.amp != null ? ' · ' + c.amp + ' A' : '') : '–');
    $('#rt-chg-push').text(same && c.pgrid != null && c.pushAgo >= 0 ?
      (c.pgrid < 0 ? '−' : '') + w(Math.abs(c.pgrid)) + ' · ' + c.pushAgo + ' s' : '–');
  }

  function renderAll() {
    renderLive();
    renderCharger();
    renderLoads();
    renderSettings();
  }

  function load() {
    return $.ajax({ url: '/api/router', dataType: 'json', cache: false, global: false }).done(function(d) {
      if (!$('#rt-live').length) return;           // page quittee
      data = d;
      var editing = dirty || Object.keys(open).some(function(k) { return open[k]; });
      if (!cfg) cfg = cfgOf(d);
      if (!editing) { cfg = cfgOf(d); renderAll(); }
      else { renderLive(); renderChargerLive(); }  // saisie en cours : mesures seulement (pas de perte de focus)
    }).fail(function(x) {
      $('#rt-reason').html('<span class="text-danger">' + A.apiErrorMsg(x, 'Lecture impossible') + '</span>');
    });
  }

  function save() {
    var bad = cfg.loads.filter(function(c) { return !c.ieee; });
    if (bad.length) { A.showAlert('Choisissez un appareil pour chaque charge', 'danger'); return; }
    var half = cfg.loads.filter(function(c) { return !!c.from !== !!c.to || (c.from && c.from === c.to); });
    if (half.length) { A.showAlert('Plage horaire : indiquez un début et une fin différents, ou aucun des deux', 'danger'); return; }
    if (cfg.charger && cfg.charger.enabled && !cfg.charger.ieee) { A.showAlert('Choisissez la borne de recharge', 'danger'); return; }
    $('#rt-save').prop('disabled', true);
    A.postJSON('/api/router', cfg).done(function(d) {
      data = d;
      setDirty(false);
      cfg = cfgOf(d);
      renderAll();
      A.showAlert(esc(d.message || 'Enregistré'));
      if (A.refreshModules) A.refreshModules();
    }).fail(function(x) {
      A.showAlert(A.apiErrorMsg(x, 'Enregistrement impossible'), 'danger');
    }).always(function() { $('#rt-save').prop('disabled', false); });
  }

  function bind() {
    var $c = $('#rt-root');
    $c.on('click', '.rt-edit', function() {
      var i = +$(this).data('i');
      open[i] = !open[i];
      renderLoads();
    });
    $c.on('click', '.rt-up, .rt-down', function() {
      var i = +$(this).data('i'), j = $(this).hasClass('rt-up') ? i - 1 : i + 1;
      if (j < 0 || j >= cfg.loads.length) return;
      var t = cfg.loads[i]; cfg.loads[i] = cfg.loads[j]; cfg.loads[j] = t;
      var o = open[i]; open[i] = open[j]; open[j] = o;
      setDirty(true);
      renderLoads();
    });
    $c.on('click', '.rt-del', function() {
      var i = +$(this).data('i');
      cfg.loads.splice(i, 1);
      open = {};
      setDirty(true);
      renderLoads();
    });
    $c.on('change input', '.rt-f', function() {
      var i = +$(this).closest('.rt-panel').data('i'), k = $(this).data('k'), c = cfg.loads[i];
      if (!c) return;
      var v = this.type === 'checkbox' ? this.checked : $(this).val();
      if (k === 'power' || k === 'minOn' || k === 'minOff' || k === 'goal') v = parseInt(v, 10) || 0;
      c[k] = v;
      setDirty(true);
      if (k === 'ieee' || k === 'goal' || k === 'hc') renderLoads();
    });
    $c.on('change', '.rt-g', function() {
      var k = $(this).data('k'), v = $(this).val();
      cfg[k] = k === 'dayEnd' ? v : (parseInt(v, 10) || 0);
      setDirty(true);
    });
    $c.on('change', '#rt-enabled', function() {
      cfg.enabled = this.checked;
      setDirty(true);
    });
    $c.on('change', '#rt-chg-on, #rt-chg-sel', function() {
      cfg.charger = cfg.charger || { ieee: '', enabled: false };
      if (this.id === 'rt-chg-on') cfg.charger.enabled = this.checked;
      else cfg.charger.ieee = $(this).val();
      setDirty(true);
      renderChargerLive();
    });
    // Ajout : choix parmi les appareils marche / arret libres (Zigbee, IP)
    $c.on('click', '#rt-add', function() {
      if (cfg.loads.length >= 8) { A.showAlert('8 charges au plus', 'warning'); return; }
      var free = (data.candidates || []).filter(function(x) {
        return !cfg.loads.some(function(o) { return o.ieee === x.ieee; });
      });
      if (!free.length) { A.showAlert('Aucun autre appareil marche / arrêt (Zigbee ou IP) disponible', 'warning'); return; }
      function group(kind, label) {
        var g = free.filter(function(x) { return x.kind === kind; });
        return g.length ? '<optgroup label="' + label + '">' + g.map(function(x) {
          return opt(x.ieee, x.name + (x.metering ? ' · mesure sa puissance' : ''), false);
        }).join('') + '</optgroup>' : '';
      }
      $('#rt-pick').html(
        '<div class="d-flex flex-wrap align-items-center gap-2 bg-body-tertiary rounded p-2 mb-2">' +
          '<select class="form-select form-select-sm" id="rt-pick-sel" style="flex:1 1 240px;max-width:420px">' +
            opt('', 'Choisir l\'appareil à piloter…', true) + group('zigbee', 'Zigbee') + group('ip', 'Appareils IP') + '</select>' +
          '<button type="button" class="btn btn-sm btn-primary" id="rt-pick-ok">Ajouter</button>' +
          '<button type="button" class="btn btn-sm btn-outline-secondary" id="rt-pick-no">Annuler</button>' +
        '</div>').show();
      $('#rt-pick-sel').trigger('focus');
    });
    $c.on('click', '#rt-pick-no', function() { $('#rt-pick').empty().hide(); });
    $c.on('click', '#rt-pick-ok', function() {
      var ieee = $('#rt-pick-sel').val();
      if (!ieee) { A.showAlert('Choisissez l\'appareil à piloter', 'warning'); return; }
      $('#rt-pick').empty().hide();
      cfg.loads.push({ ieee: ieee, name: '', power: 0, minOn: 5, minOff: 5, from: '', to: '', goal: 0, hc: false });
      open = {};
      open[cfg.loads.length - 1] = true;
      setDirty(true);
      renderLoads();
    });
    $c.on('click', '#rt-save', save);
    $c.on('click', '#rt-cancel', function() { setDirty(false); open = {}; cfg = cfgOf(data); renderAll(); });
  }

  function page() {
    data = null; cfg = null; open = {}; dirty = false;
    A.setContent(
      '<div class="container py-3" id="rt-root">' +
        '<div class="d-flex flex-wrap align-items-center gap-2 mb-3">' +
          '<span class="text-warning">' + SUN + '</span><h4 class="mb-0">Routeur solaire</h4>' +
          '<span class="badge bg-info text-dark">Bêta</span>' +
          '<span id="rt-state" class="badge bg-light text-muted border">…</span>' +
          '<div class="form-check form-switch ms-auto m-0"><input class="form-check-input" type="checkbox" role="switch" id="rt-enabled">' +
            '<label class="form-check-label small" for="rt-enabled">Routeur activé</label></div>' +
        '</div>' +
        '<div class="small text-muted mb-2">Fonction en test : surveillez ses premières journées et signalez-nous tout comportement inattendu.</div>' +
        '<div class="row g-3 mb-2" id="rt-live"></div>' +
        '<div class="small text-muted mb-3" id="rt-reason">Chargement…</div>' +
        '<div id="rt-charger"></div>' +
        '<div class="card mb-3"><div class="card-body">' +
          '<div class="d-flex align-items-center gap-2 mb-1"><h6 class="mb-0">Charges, par priorité</h6>' +
            '<button type="button" class="btn btn-sm btn-outline-dark ms-auto" id="rt-add">Ajouter une charge</button></div>' +
          '<div class="small text-muted mb-2">Allumées dans cet ordre quand le surplus suffit, coupées dans l\'ordre inverse.</div>' +
          '<div id="rt-pick" style="display:none"></div>' +
          '<ul class="list-group list-group-flush" id="rt-loads"></ul>' +
        '</div></div>' +
        '<div class="card mb-3"><div class="card-body"><h6 class="mb-2">Réglages</h6><div id="rt-settings"></div></div></div>' +
        '<div class="d-flex align-items-center gap-2">' +
          '<span class="small text-warning-emphasis" id="rt-dirty" style="display:none">Modifications non enregistrées</span>' +
          '<button type="button" class="btn btn-sm btn-outline-secondary ms-auto" id="rt-cancel">Annuler</button>' +
          '<button type="button" class="btn btn-sm btn-outline-primary" id="rt-save">Enregistrer</button>' +
        '</div>' +
      '</div>');
    bind();
    load();
    A.pageInterval(load, 5000);
  }

  A.registerPage('router', page);
})();
