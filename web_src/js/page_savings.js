// ============================================================================
// LiXee-Box - Economies (#savings), menu Mesures et bandeau du tarif
//
// Conseils calcules par la box (GET /api/energy/advice, energy_advice.cpp,
// regles de ECONOMIES.md) : meteo de l'electricite, risque de coupure, cout
// de l'instant, mois en cours et budget, consommation de fond, abonnement,
// comparaison des options du tarif reglemente, alertes. La page n'ajoute
// aucun calcul : LiXee-Assist et MQTT affichent les memes resultats.
// Graphes (Chart.js, charge a la demande) : 24 h et consommation de fond,
// jours du mois et budget, plus forts appels par mois et abonnement, cout
// annuel par option et part des heures creuses.
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  function num(v) { var n = Number(v); return (v == null || !isFinite(n)) ? 0 : n; }
  function fmt(v, d) { return num(v).toLocaleString('fr-FR', { minimumFractionDigits: d, maximumFractionDigits: d }); }
  function eur(v, d) { return fmt(v, d == null ? 2 : d) + ' €'; }

  var WEATHER_COLORS = {
    surplus: '#1e8449', cheap: '#27ae60', flat: '#2980b9',
    normal: '#d68910', expensive: '#5d6d7e', peak: '#c0392b'
  };
  var RISK_COLORS = { low: '#27ae60', medium: '#d68910', high: '#c0392b' };
  var COLOR_LABEL = { blue: 'bleu', white: 'blanc', red: 'rouge' };
  var COLOR_BADGE = { blue: '#2980b9', white: '#95a5a6', red: '#c0392b' };
  var MONTHS_S = ['janv.', 'févr.', 'mars', 'avr.', 'mai', 'juin', 'juil.', 'août', 'sept.', 'oct.', 'nov.', 'déc.'];
  var C_BAR = '#85929e', C_GOOD = '#27ae60', C_WARN = '#d68910', C_BAD = '#c0392b', C_BLUE = '#2980b9', C_OLD = '#c8ced3';

  // ---------------------------------------------------------------- graphes
  var charts = [];
  var chartLib = null;
  function loadChartLib() {
    if (!chartLib) chartLib = A.loadScripts(['js/chart.umd.min.js']);
    return chartLib;
  }
  function destroyCharts() { while (charts.length) { try { charts.pop().destroy(); } catch (e) {} } }
  function canvas(id, h) {
    return '<div class="mt-3" style="position:relative;height:' + (h || 170) + 'px;"><canvas id="' + id + '"></canvas></div>';
  }
  function makeChart(id, cfg) {
    var el = document.getElementById(id);
    if (!el || !window.Chart) return;
    cfg.options = $.extend(true, {
      responsive: true, maintainAspectRatio: false, animation: false,
      plugins: { legend: { display: false } },
      scales: { x: { grid: { display: false }, ticks: { font: { size: 10 } } }, y: { beginAtZero: true, ticks: { font: { size: 10 } } } }
    }, cfg.options || {});
    charts.push(new Chart(el.getContext('2d'), cfg));
  }
  // Ligne horizontale de reference (dataset de type ligne, sans points)
  function refLine(label, value, n, color, dash) {
    var data = [];
    for (var i = 0; i < n; i++) data.push(value);
    return { type: 'line', label: label, data: data, borderColor: color, borderWidth: 2, borderDash: dash || [],
             pointRadius: 0, pointHitRadius: 0, fill: false, order: 0 };
  }

  // ---------------------------------------------------------------- cartes
  function card(title, body, extra, wide) {
    return '<div class="' + (wide ? 'col-12' : 'col-md-6 col-xl-4') + '"><div class="card h-100 shadow-sm"' + (extra || '') + '>' +
             '<div class="card-body"><h6 class="card-title text-uppercase text-muted small mb-3">' + title + '</h6>' +
             body + '</div></div></div>';
  }

  function weatherCard(w, costPerHour) {
    if (!w) return '';
    var c = WEATHER_COLORS[w.level] || '#2980b9';
    var meta = [];
    if (w.price != null) meta.push(fmt(w.price, 4) + ' €/kWh');
    if (costPerHour != null) meta.push('en ce moment ' + eur(costPerHour) + ' / h');
    if (w.next) meta.push('prochain changement à ' + esc(w.next));
    var tomorrow = w.tomorrow ? '<span class="badge ms-2" style="background:' + COLOR_BADGE[w.tomorrow] + ';">Demain : ' +
                                COLOR_LABEL[w.tomorrow] + '</span>' : '';
    return card('Météo de l\'électricité',
      '<div class="d-flex align-items-center mb-2"><span class="rounded-circle me-2" style="width:14px;height:14px;background:' + c + ';display:inline-block;"></span>' +
        '<span class="fs-5 fw-semibold" style="color:' + c + ';">' + esc(w.title) + '</span>' + tomorrow + '</div>' +
      '<p class="mb-2">' + esc(w.text) + '</p>' +
      (meta.length ? '<div class="small text-muted">' + meta.join(' · ') + '</div>' : ''),
      ' style="border-left:6px solid ' + c + ';"');
  }

  // Marge avant coupure : filtre de coupure du Linky, le meme pourcentage que
  // la carte de depassement du tableau de bord (detail et appareils la-bas)
  function riskCard(r) {
    if (!r) return '';
    var c = RISK_COLORS[r.level] || '#27ae60';
    var pct = Math.round(num(r.pct != null ? r.pct : num(r.ratio) * 100));
    var w = Math.max(0, Math.min(100, pct));
    var body, right;
    if (r.phase && r.phases && r.phases.length === 3) {
      right = 'phase ' + r.phase + ' à ' + pct + ' %';
      body = '<div class="mb-2">' + r.phases.map(function(p, i) {
        if (p == null) return '';
        var pc = Math.max(0, Math.min(100, num(p)));
        var col = pc >= 90 ? C_BAD : (pc >= 70 ? C_WARN : C_GOOD);
        return '<div class="d-flex align-items-center gap-2 small mb-1">' +
          (i + 1 === r.phase ? '<b style="width:4.2em;">Phase ' + (i + 1) + '</b>' : '<span style="width:4.2em;">Phase ' + (i + 1) + '</span>') +
          '<div class="flex-grow-1 rounded" style="height:8px;background:var(--bs-tertiary-bg);"><div class="rounded h-100" style="width:' + pc + '%;background:' + col + ';"></div></div>' +
          '<b style="width:3em;text-align:right;">' + Math.round(num(p)) + ' %</b></div>';
      }).join('') + '</div>';
    } else {
      right = 'compteur à ' + pct + ' % de sa coupure';
      // Jauge en trois zones (moins de 70 %, 70 a 90 %, 90 % et plus) et curseur
      body =
        '<div class="position-relative mb-1" style="height:14px;">' +
          '<div class="d-flex h-100 rounded overflow-hidden">' +
            '<div style="width:70%;background:rgba(39,174,96,.22);"></div><div style="width:20%;background:rgba(214,137,16,.25);"></div><div style="width:10%;background:rgba(192,57,43,.25);"></div>' +
          '</div>' +
          '<div class="position-absolute top-0 h-100 rounded" style="left:0;width:' + w + '%;background:' + c + ';opacity:0.85;"></div>' +
        '</div>' +
        '<div class="position-relative small text-muted mb-2" style="height:1.3em;">' +
          '<span class="position-absolute" style="left:70%;transform:translateX(-50%);">70 %</span>' +
          '<span class="position-absolute" style="left:90%;transform:translateX(-50%);">90 %</span></div>';
    }
    var text = esc(r.text);
    if (r.level === 'high') text += ' <a href="#energy">Tableau de bord ›</a>';
    return card('Marge avant coupure',
      '<div class="d-flex justify-content-between align-items-baseline mb-1"><span class="fs-5 fw-semibold" style="color:' + c + ';">' + esc(r.label) + '</span>' +
        '<span class="text-muted small">' + right + '</span></div>' + body +
      '<p class="mb-1">' + text + '</p><div class="small text-muted">Filtre de coupure du Linky, comme sur le tableau de bord</div>');
  }


  // ------------------------------------------------- verifier ma facture
  // Hors de #savings-cards (rafraichi chaque minute) : la saisie reste.
  // Calcul par la box (GET /api/energy/bill, energy_bill.cpp) ; la page ne
  // fait que la comparaison avec les index saisis de la facture.
  var bill = { data: null, typed: {}, cost: {} };

  function isoDay(dt) {
    return dt.getFullYear() + '-' + ('0' + (dt.getMonth() + 1)).slice(-2) + '-' + ('0' + dt.getDate()).slice(-2);
  }
  function ddmm(iso, year) {
    var p = String(iso || '').split('-');
    return p.length === 3 ? p[2] + '/' + p[1] + (year ? '/' + p[0] : '') : '';
  }
  function parseIdx(v) {
    var s = String(v || '').replace(/\s/g, '').replace(',', '.');
    return s === '' ? null : (isFinite(Number(s)) ? Number(s) : NaN);
  }
  // Periode par defaut : le dernier cycle complet (jour de releve de Config Energie)
  function billDefaults(day) {
    var now = new Date(), d = day >= 1 && day <= 28 ? day : 1;
    var start = new Date(now.getFullYear(), now.getMonth() - (now.getDate() < d ? 1 : 0), d);
    var to = new Date(start.getTime()); to.setDate(to.getDate() - 1);
    var from = new Date(start.getFullYear(), start.getMonth() - 1, d);
    return { from: isoDay(from), to: isoDay(to) };
  }

  function billCard() {
    return '<div class="col-12"><div class="card shadow-sm"><div class="card-body">' +
      '<h6 class="card-title text-uppercase text-muted small mb-3">Vérifier ma facture</h6>' +
      '<div class="d-flex flex-wrap align-items-end gap-2 mb-2">' +
        '<div><label class="small text-muted d-block">Du (premier jour)</label><input type="date" class="form-control form-control-sm" id="bill-from"></div>' +
        '<div><label class="small text-muted d-block">Au (dernier jour)</label><input type="date" class="form-control form-control-sm" id="bill-to"></div>' +
        '<button type="button" class="btn btn-sm btn-dark" id="bill-go">Comparer</button>' +
        '<span class="small text-muted" id="bill-days"></span>' +
      '</div>' +
      '<div class="small text-muted mb-2">Dates de relevé imprimées sur la facture. La box prend l\'index de minuit au début du premier jour et à la fin du dernier.</div>' +
      '<div class="small mb-2" id="bill-avail"></div>' +
      '<div id="bill-out"></div>' +
    '</div></div></div>';
  }

  function billInput(c, k) {
    var t = bill.typed[c.attr] || {};
    return '<input class="form-control form-control-sm text-end bill-ix" style="min-width:100px" data-a="' + c.attr + '" data-k="' + k +
           '" inputmode="decimal" value="' + esc(t[k] || '') + '" placeholder="' + (k === 'o' ? 'ancien index' : 'nouvel index') + '">';
  }

  // Version 2 : 1. index du compteur (facture / box), 2. consommation, 3. cout
  function billRender() {
    var d = bill.data;
    if (!d) return;
    if (d.error) { $('#bill-days').text(''); $('#bill-out').html('<div class="alert alert-warning py-2 small mb-0">' + esc(d.error) + '</div>'); return; }
    $('#bill-days').text(d.days + ' jour' + (d.days > 1 ? 's' : ''));
    var tags = ['<span class="badge text-wrap text-start bg-success-subtle text-success-emphasis">Relevés complets : ' + d.days + ' jour' + (d.days > 1 ? 's archivés' : ' archivé') + '</span>'];
    if (d.ongoing) tags.push('<span class="badge text-wrap text-start bg-info-subtle text-info-emphasis">Finit aujourd\'hui : index de fin actuel</span>');
    var cads = d.cadrans || [], multi = cads.length > 1;

    // 1. Index : debut et fin de chaque cadran
    var ix = '';
    cads.forEach(function(c) {
      var lab = multi ? esc(c.label) + ' · ' : '';
      ix += '<tr><td>' + lab + 'début · ' + ddmm(d.from) + '</td><td>' + billInput(c, 'o') + '</td>' +
              '<td class="text-end">' + fmt(c.start, 1) + '</td><td class="text-end" id="bill-io-' + c.attr + '"></td><td id="bill-so-' + c.attr + '"></td></tr>' +
            '<tr><td>' + lab + 'fin · ' + ddmm(d.to) + '</td><td>' + billInput(c, 'n') + '</td>' +
              '<td class="text-end">' + fmt(c.end, 1) + '</td><td class="text-end" id="bill-in-' + c.attr + '"></td><td id="bill-sn-' + c.attr + '"></td></tr>';
    });

    // 2. Consommation : box, facture (nouvel - ancien index saisis), ecart
    var co = '', tb = 0;
    cads.forEach(function(c) {
      tb += num(c.kwh);
      co += '<tr><td>' + esc(c.label) + '</td><td class="text-end" id="bill-f-' + c.attr + '">–</td>' +
            '<td class="text-end fw-semibold">' + fmt(c.kwh, 1) + ' kWh</td><td class="text-end" id="bill-g-' + c.attr + '"></td></tr>';
    });
    if (multi) {
      co += '<tr class="table-light"><td class="fw-semibold">Total</td><td class="text-end fw-semibold" id="bill-f-tot">–</td>' +
            '<td class="text-end fw-semibold">' + fmt(tb, 1) + ' kWh</td><td class="text-end fw-semibold" id="bill-g-tot"></td></tr>';
    }

    // 3. Montants : lignes de la facture, HT ou TTC selon Config Energie
    var c = d.cost || {}, ht = !!c.ht, nj = d.days + ' jour' + (d.days > 1 ? 's' : ''), cr = '';
    var lines = billLines(d);
    lines.forEach(function(l) {
      cr += '<tr><td>' + l.label + '</td><td><input class="form-control form-control-sm text-end bill-cx" style="min-width:90px" data-l="' + l.k +
            '" inputmode="decimal" value="' + esc(bill.cost[l.k] || '') + '"></td><td class="text-end">' + eur(l.box) + '</td>' +
            '<td class="text-end" id="bill-cg-' + l.k + '"></td></tr>';
    });
    if (ht) {
      cr += '<tr class="table-light"><td class="fw-semibold">Total HT</td><td class="text-end fw-semibold" id="bill-cf-ht">–</td>' +
            '<td class="text-end fw-semibold">' + eur(c.totalHT) + '</td><td class="text-end fw-semibold" id="bill-cg-ht"></td></tr>' +
            '<tr><td>TVA ' + fmt(c.vatRate, 1) + ' %</td><td></td><td class="text-end">' + eur(c.vat) + '</td><td></td></tr>';
    }
    cr += '<tr class="table-light"><td class="fw-semibold">Total TTC</td><td><input class="form-control form-control-sm text-end bill-cx" style="min-width:90px" data-l="ttc" inputmode="decimal" value="' +
          esc(bill.cost.ttc || '') + '"></td><td class="text-end fw-semibold">' + eur(c.total) + '</td><td class="text-end fw-semibold" id="bill-cg-ttc"></td></tr>';

    var H = function(s) { return '<div class="fw-semibold small mt-3 mb-1">' + s + '</div>'; };
    $('#bill-out').html(
      '<div class="d-flex flex-wrap gap-2 mb-2">' + tags.join('') + '</div>' +
      H('1. Index du compteur (kWh)') +
      '<div class="table-responsive"><table class="table table-sm align-middle small mb-1"><thead><tr>' +
        '<th>Relevé</th><th class="text-end">Facture</th><th class="text-end">Box</th><th class="text-end">Écart</th><th></th>' +
      '</tr></thead><tbody>' + ix + '</tbody></table></div>' +
      '<div class="small text-muted">Index « ancien » et « nouvel » (ou « relevé début » et « relevé fin ») de la facture. ' +
        'Box : index à minuit au début du ' + ddmm(d.from, true) + ' et à la fin du ' + ddmm(d.to, true) + '.</div>' +
      H('2. Consommation') +
      '<table class="table table-sm small mb-1" style="max-width:560px"><thead><tr><th>Cadran</th><th class="text-end">Facture</th><th class="text-end">Box</th><th class="text-end">Écart</th></tr></thead>' +
        '<tbody>' + co + '</tbody></table>' +
      H('3. Montants ' + (ht ? 'hors TVA, comme les lignes de la facture' : 'TTC') + ' (prix de Config Énergie)') +
      (c.pricesMissing ? '<div class="small text-warning-emphasis mb-1">Prix du kWh non saisis dans <a href="#configEnergy">Config Énergie</a>.</div>' : '') +
      '<div class="table-responsive"><table class="table table-sm align-middle small mb-1" style="max-width:680px"><thead><tr><th>Ligne</th>' +
        '<th class="text-end">Facture' + (ht ? ' HT' : '') + '</th><th class="text-end">Box' + (ht ? ' HT' : '') + '</th><th class="text-end">Écart</th></tr></thead>' +
        '<tbody>' + cr + '</tbody></table></div>' +
      '<div class="small text-muted">Montants de la facture facultatifs. L\'abonnement y est souvent facturé d\'avance, pour le mois qui suit le relevé : ' +
        'la box le compte au prorata de la période (' + nj + '). ' +
        (ht ? '' : 'Avec des prix TTC, l\'accise et la CTA sont déjà dans le kWh et l\'abonnement. ') +
        'Une facture à index estimés (mention « E » ou « estimé ») peut s\'écarter : elle sera régularisée au prochain relevé réel.</div>');
    billCompare();
  }

  // Lignes de montant de la box : HT si les prix sont saisis HT, sinon TTC
  function billLines(d) {
    var c = d.cost || {}, ht = !!c.ht, nj = d.days + ' jour' + (d.days > 1 ? 's' : ''), out = [];
    (d.cadrans || []).forEach(function(x) {
      var pr = ht ? num(x.priceHT) : num(x.price);
      if (pr > 0) out.push({ k: 'e' + x.attr, label: 'Consommation ' + esc(x.label) + ' · ' + fmt(x.kwh, 1) + ' kWh × ' + fmt(pr, 4) + ' €', box: num(x.kwh) * pr });
    });
    var acc = ht ? num(c.acciseHT) : num(c.accise);
    if (acc > 0) out.push({ k: 'acc', label: 'Accise' + (ht ? ' · ' + fmt(d.kwh, 1) + ' kWh × ' + fmt(c.cspeHT, 5) + ' €' : ''), box: acc });
    out.push({ k: 'abo', label: 'Abonnement · ' + nj, box: ht ? num(c.aboHT) : num(c.abo) });
    var cta = ht ? num(c.ctaHT) : num(c.cta);
    if (cta > 0) out.push({ k: 'cta', label: 'CTA · ' + nj, box: cta });
    return out;
  }

  function eurGap(g) {
    var c = Math.abs(g) < 0.5 ? C_GOOD : (Math.abs(g) < 5 ? C_WARN : C_BAD);
    return '<span style="color:' + c + '">' + (g > 0 ? '+' : '') + fmt(g, 2) + ' €</span>';
  }

  function idxStatus(g) {
    if (g == null) return '';
    return Math.abs(g) < 1 ? '<span class="badge bg-success-subtle text-success-emphasis">conforme</span>'
                           : '<span class="badge bg-danger-subtle text-danger-emphasis">écart</span>';
  }

  // Colonnes calculees d'apres les index saisis (sans redessiner les champs)
  function billCompare() {
    var d = bill.data;
    if (!d || d.error) return;
    var tb = 0, tf = 0, anyF = false;
    (d.cadrans || []).forEach(function(c) {
      var t = bill.typed[c.attr] || {}, o = parseIdx(t.o), n = parseIdx(t.n);
      var go = o != null && isFinite(o) ? num(c.start) - o : null, gn = n != null && isFinite(n) ? num(c.end) - n : null;
      $('#bill-io-' + c.attr).html(go == null ? '' : gapCell(go));
      $('#bill-so-' + c.attr).html(idxStatus(go));
      $('#bill-in-' + c.attr).html(gn == null ? '' : gapCell(gn));
      $('#bill-sn-' + c.attr).html(idxStatus(gn));
      var fk = go != null && gn != null ? n - o : null;
      if (fk != null) { anyF = true; tf += fk; }
      tb += num(c.kwh);
      $('#bill-f-' + c.attr).html(fk == null ? '–' : fmt(fk, 0) + ' kWh');
      $('#bill-g-' + c.attr).html(fk == null ? '' : gapCell(num(c.kwh) - fk));
    });
    var pct = anyF && tf ? (tb - tf) / tf * 100 : null;
    $('#bill-f-tot').html(anyF ? fmt(tf, 0) + ' kWh' : '–');
    // Montants : ecart box - facture par ligne, total HT des lignes saisies
    var sumF = 0, sumB = 0, anyC = false;
    billLines(d).forEach(function(l) {
      var v = parseIdx(bill.cost[l.k]);
      var ok = v != null && isFinite(v);
      $('#bill-cg-' + l.k).html(ok ? eurGap(l.box - v) : '');
      if (ok) { anyC = true; sumF += v; sumB += l.box; }
    });
    $('#bill-cf-ht').html(anyC ? eur(sumF) : '–');
    $('#bill-cg-ht').html(anyC ? eurGap(sumB - sumF) : '');
    var vt = parseIdx(bill.cost.ttc);
    $('#bill-cg-ttc').html(vt != null && isFinite(vt) ? eurGap(num((d.cost || {}).total) - vt) : '');
    $('#bill-g-tot').html(pct == null ? '' : '<span style="color:' + (Math.abs(pct) < 1 ? C_GOOD : (Math.abs(pct) < 3 ? C_WARN : C_BAD)) + '">' +
      (pct > 0 ? '+' : '') + fmt(pct, 2) + ' %</span>');
  }

  function gapCell(g) {
    var c = Math.abs(g) < 1 ? C_GOOD : (Math.abs(g) < 10 ? C_WARN : C_BAD);
    return '<span style="color:' + c + '">' + (g > 0 ? '+' : '') + fmt(g, 1) + ' kWh</span>';
  }

  function billLoad() {
    var f = String($('#bill-from').val() || '').replace(/-/g, ''), t = String($('#bill-to').val() || '').replace(/-/g, '');
    if (!f || !t) { $('#bill-out').html('<div class="small text-danger">Choisissez les deux dates.</div>'); return; }
    $('#bill-out').html('<div class="small text-muted">Calcul…</div>');
    $.getJSON('/api/energy/bill', { from: f, to: t }).then(function(d) { bill.data = d; billRender(); },
      function() { bill.data = { error: 'Calcul impossible (box injoignable ?)' }; billRender(); });
  }

  function billInit() {
    bill = { data: null, typed: {}, cost: {} };
    $(document).off('click.bill').on('click.bill', '#bill-go', billLoad);
    $(document).off('input.billc').on('input.billc', '.bill-cx', function() {
      bill.cost[$(this).attr('data-l')] = $(this).val();
      billCompare();
    });
    $(document).off('input.bill').on('input.bill', '.bill-ix', function() {
      var a = $(this).attr('data-a'), k = $(this).attr('data-k');
      (bill.typed[a] = bill.typed[a] || {})[k] = $(this).val();
      billCompare();
    });
    $.getJSON('/api/energy/bill').then(function(i) {
      var a = i && i.availableFrom;
      $('#bill-avail').html(a
        ? '<span class="text-muted">Vérification possible pour les factures qui commencent le <b>' + ddmm(a, true) + '</b> ou après (début des relevés jour par jour de la box).</span>'
        : '<span class="text-warning-emphasis">La box n\'a pas encore de relevé jour par jour : vérification possible dans quelques jours.</span>');
      if (a) $('#bill-from, #bill-to').attr('min', a);
      $('#bill-from, #bill-to').attr('max', isoDay(new Date()));
    }, function() {});
    $.getJSON('/api/config/general').then(function(cfg) { return cfg.billDay; }, function() { return 1; }).then(function(day) {
      var p = billDefaults(num(day));
      $('#bill-from').val(p.from);
      $('#bill-to').val(p.to);
      billLoad();
    });
  }

  function monthCard(m) {
    if (!m) return '';
    var unit = m.unit === 'EUR' ? ' €' : ' kWh';
    var d = m.unit === 'EUR' ? 2 : 1;
    var since = m.billCycle && m.start ? 'Depuis le ' + ddmm(m.start) : 'Depuis le 1er';
    var body = '<div class="d-flex justify-content-between"><div><div class="small text-muted">' + since + '</div>' +
                 '<div class="fs-5 fw-semibold">' + fmt(m.soFar, d) + unit + '</div></div>' +
               '<div class="text-end"><div class="small text-muted">Au rythme actuel</div>' +
                 '<div class="fs-5 fw-semibold">' + fmt(m.projected, d) + unit + '</div></div></div>';
    if (m.budget) {
      var pct = Math.round(num(m.projected) / num(m.budget) * 100);
      var c = pct > 100 ? C_BAD : (pct > 90 ? C_WARN : C_GOOD);
      body += '<div class="mt-3 small">Objectif : ' + eur(m.budget, 0) + ' / mois &middot; <a href="#configEnergy?focus=budget">modifier</a></div>' +
              '<div class="progress mb-1" style="height:10px;"><div class="progress-bar" style="width:' + Math.min(100, pct) + '%;background:' + c + ';"></div></div>' +
              '<div class="small" style="color:' + c + ';">' + (pct > 100
                ? 'Au rythme actuel, le mois dépassera l\'objectif de ' + eur(num(m.projected) - num(m.budget), 0) + '.'
                : 'Au rythme actuel, le mois restera dans l\'objectif (' + pct + ' %).') + '</div>';
      if (m.hourlyBudgetWh) body += '<div class="small text-muted mt-1">Soit en moyenne ' + fmt(m.hourlyBudgetWh, 0) + ' Wh par heure.</div>';
    } else if (m.unit !== 'EUR') {
      body += '<div class="small text-muted mt-2">Saisissez vos prix dans <a href="#configEnergy">Config Énergie</a> pour voir les montants en euros.</div>';
    } else {
      body += '<div class="small text-muted mt-2">Fixez un objectif dans <a href="#configEnergy?focus=budget">Config Énergie</a> pour suivre le mois.</div>';
    }
    if (m.subscriptionMissing) {
      body += '<div class="small text-warning-emphasis mt-2">L\'abonnement n\'est pas saisi dans <a href="#configEnergy">Config Énergie</a> : les coûts sont sous-estimés.</div>';
    }
    if (m.daily && m.daily.length) body += canvas('sv-month');
    return card(m.billCycle ? 'Cycle de facturation en cours' : 'Mois en cours', body);
  }

  function drawMonth(m) {
    if (!m || !m.daily || !m.daily.length) return;
    var labels = [], data = [], colors = [], n = num(m.days) || m.daily.length;
    var lim = num(m.budgetDay);
    var p0 = String(m.start || '').split('-'), d0 = p0.length === 3 ? new Date(+p0[0], +p0[1] - 1, +p0[2]) : null;
    for (var i = 0; i < n; i++) {
      var dl = d0 ? new Date(d0.getFullYear(), d0.getMonth(), d0.getDate() + i).getDate() : i + 1;
      labels.push(String(dl));
      var v = i < m.daily.length ? num(m.daily[i]) : null;
      data.push(v);
      colors.push(lim > 0 && v > lim ? C_BAD : (i === m.daily.length - 1 ? '#aab7b8' : C_BLUE));
    }
    var u = m.unit === 'EUR' ? ' €' : ' kWh';
    var ds = [{ type: 'bar', label: m.unit === 'EUR' ? 'Coût du jour' : 'Consommation du jour', data: data, backgroundColor: colors, order: 1 }];
    if (lim > 0) ds.push(refLine('Budget du jour', lim, n, C_WARN, [5, 4]));
    makeChart('sv-month', {
      data: { labels: labels, datasets: ds },
      options: { plugins: { legend: { display: lim > 0, labels: { boxWidth: 10, font: { size: 10 } } },
                 tooltip: { callbacks: { label: function(c) { return c.dataset.label + ' : ' + fmt(c.parsed.y, m.unit === 'EUR' ? 2 : 1) + u; },
                                         title: function(c) { return 'Le ' + c[0].label; } } } } }
    });
  }

  // ---------------------------------------------------------------- DJU
  // Chauffage a meteo egale : degres-jours (base 18 degC) et consommation
  function monthLabel(m, full) {
    var p = String(m || '').split('-'), i = parseInt(p[1], 10) - 1;
    var n = full ? ['janvier', 'février', 'mars', 'avril', 'mai', 'juin', 'juillet', 'août', 'septembre', 'octobre', 'novembre', 'décembre'][i]
                 : MONTHS_S[i];
    return n ? n + (full ? ' ' + p[0] : '') : m;
  }
  function pctText(p) { return fmt(Math.abs(num(p)), 0) + ' %'; }
  // Verdict : l'ecart du mois dernier vient-il de la meteo ou des habitudes ?
  function kwhSigned(v) { return (num(v) > 0 ? '+' : num(v) < 0 ? '−' : '') + fmt(Math.abs(num(v)), 0) + ' kWh'; }
  function verdictHtml(v) {
    if (!v) return '';
    var cur = monthLabel(v.cur, true), ref = monthLabel(v.ref, true);
    var Cur = cur.charAt(0).toUpperCase() + cur.slice(1);
    if (v.weak) {
      return '<div class="mb-3"><div class="fw-semibold">' + Cur + ' face à ' + ref + '</div>' +
             '<div class="small text-muted">Votre consommation électrique suit trop peu le froid pour séparer la part de la météo ' +
             'de celle de vos habitudes (chauffage non électrique ?).</div></div>';
    }
    var pct = num(v.pct), hp = num(v.habitsPct), w = num(v.weather), h = num(v.habits);
    var down = pct < 0, milder = num(v.dju) < num(v.refDju);
    var weatherWord = milder ? 'plus doux' : 'plus froid';
    var djuTxt = '(' + fmt(v.dju, 0) + ' DJU au lieu de ' + fmt(v.refDju, 0) + ')';
    var head = Cur + ' : ' + (pct > 0 ? '+' : pct < 0 ? '−' : '') + fmt(Math.abs(pct), 0) + ' % par rapport à ' + ref;
    var habitsTxt = 'À météo égale, vous consommez ' + fmt(Math.abs(hp), 0) + ' % de ' + (hp < 0 ? 'moins' : 'plus');
    var icon, color, line, sub = '';
    if (Math.abs(hp) < 3) {
      if (Math.abs(pct) < 3) {
        icon = 'ti-equal'; color = C_BLUE; line = 'Consommation stable, et stable aussi à météo égale.';
      } else {
        icon = 'ti-cloud'; color = C_WARN;
        line = 'La ' + (down ? 'baisse' : 'hausse') + ' vient de la météo : ' + cur + ' a été ' + weatherWord + ' ' + djuTxt + '.';
      }
      sub = habitsTxt + ' : vos habitudes n\'ont presque pas changé.';
    } else if ((w < 0) === (h < 0)) {
      if (Math.abs(w) >= Math.abs(h)) {
        icon = 'ti-cloud'; color = C_WARN;
        line = 'La ' + (down ? 'baisse' : 'hausse') + ' vient surtout de la météo : ' + cur + ' a été ' + weatherWord + ' ' + djuTxt + '.';
        sub = habitsTxt + '.';
      } else if (h < 0) {
        icon = 'ti-thumb-up'; color = C_GOOD;
        line = 'La baisse vient surtout de vous : ' + habitsTxt.charAt(0).toLowerCase() + habitsTxt.slice(1) + '.';
      } else {
        icon = 'ti-alert-triangle'; color = C_BAD;
        line = 'La hausse vient surtout de vos habitudes : ' + habitsTxt.charAt(0).toLowerCase() + habitsTxt.slice(1) + '.';
      }
    } else if (h > 0) {
      icon = 'ti-alert-triangle'; color = C_BAD;
      line = Cur + ' a été ' + weatherWord + ', mais ' + habitsTxt.charAt(0).toLowerCase() + habitsTxt.slice(1) +
             (milder ? ' : la baisse aurait dû être plus forte.' : '.');
    } else {
      icon = 'ti-thumb-up'; color = C_GOOD;
      line = Cur + ' a été ' + weatherWord + ', mais ' + habitsTxt.charAt(0).toLowerCase() + habitsTxt.slice(1) + ' : vos efforts compensent.';
    }
    var glyph = { 'ti-cloud': '&#9729;', 'ti-thumb-up': '&#10004;', 'ti-alert-triangle': '&#9888;', 'ti-equal': '=' }[icon];
    var tiles = [['Écart total', kwhSigned(num(v.kwh) - num(v.refKwh))], ['dont météo', kwhSigned(w)], ['dont vos habitudes', kwhSigned(h)]];
    return '<div class="mb-3">' +
      '<div class="fw-semibold">' + head + '</div>' +
      '<div style="color:' + color + ';">' + glyph + ' ' + line + '</div>' +
      (sub ? '<div class="small text-muted">' + sub + '</div>' : '') +
      (v.mode === 'month' ? '<div class="small text-muted">Comparaison au mois précédent : la box n\'a pas encore un an d\'historique.</div>' : '') +
      canvas('sv-dju-v', 150) +
      '<div class="row g-2 mt-1">' + tiles.map(function(t) {
        return '<div class="col"><div class="rounded-3 p-2 h-100" style="background:var(--bs-tertiary-bg);"><div class="small text-muted">' + t[0] + '</div>' +
               '<div class="fw-semibold">' + t[1] + '</div></div></div>';
      }).join('') + '</div></div><hr class="my-3">';
  }
  function drawVerdict(v) {
    if (!v || v.weak || !document.getElementById('sv-dju-v')) return;
    var ref = num(v.refKwh), w = num(v.weather), h = num(v.habits), cur = num(v.kwh);
    var labels = [monthLabel(v.ref, true), 'météo', 'vos habitudes', monthLabel(v.cur, true)];
    var data = [[0, ref], [ref, ref + w], [ref + w, ref + w + h], [0, cur]];
    var colors = ['#85929e', '#5dade2', h <= 0 ? C_GOOD : C_BAD, C_BLUE];
    var deltas = [ref, w, h, cur];
    var lo = Math.min(ref, ref + w, ref + w + h, cur), hi = Math.max(ref, ref + w, ref + w + h, cur);
    var step = Math.pow(10, Math.floor(Math.log10(Math.max(hi, 1))) - 1);
    var yMin = Math.max(0, Math.floor((lo - (hi - lo) * 0.6) / step) * step);
    makeChart('sv-dju-v', {
      type: 'bar',
      data: { labels: labels, datasets: [{ data: data, backgroundColor: colors, borderSkipped: false, barPercentage: 0.6 }] },
      options: {
        plugins: { tooltip: { callbacks: { label: function(c) {
          var i = c.dataIndex;
          return i === 1 || i === 2 ? kwhSigned(deltas[i]) : fmt(deltas[i], 0) + ' kWh';
        } } } },
        // Axe resserre autour des valeurs : sinon la meteo et les habitudes ne sont que des traits
        scales: { y: { beginAtZero: false, min: yMin, ticks: { font: { size: 10 } } } }
      }
    });
  }

  function djuCard(j) {
    if (!j || j.source === 'none' && j.reason === 'off') return '';
    var title = 'Chauffage et météo (DJU)';
    var help = '<div class="small mb-2"><a href="javascript:void(0)" onclick="showPopup(\'popupHelpDju\')">Qu\'est-ce que le DJU ?</a> ' +
               '<span class="text-muted">Le froid de chaque jour, pour comparer votre chauffage à météo égale.</span></div>';
    if (j.source === 'none') {
      return card(title, help + '<p class="small mb-0">Pour comparer votre chauffage à météo égale, indiquez la position de la box dans ' +
        '<a href="#configHorloge">Système &rsaquo; Horloge</a> ou choisissez une sonde extérieure dans ' +
        '<a href="#configEnergy">Config Énergie &rsaquo; Graphiques</a>.</p>');
    }
    var om = j.om || {}, months = j.months || [];
    var haveT = months.some(function(m) { return num(m.dT) > 0; });
    var src = j.source === 'openmeteo'
      ? 'Températures : Open-Meteo à la position de la box (<a href="https://open-meteo.com/" target="_blank" rel="noopener noreferrer">Open-Meteo.com</a>)'
      : 'Températures : sonde des graphiques ' + esc(j.sensor || '');
    src = '<div class="small text-muted mt-2">' + src + ' &middot; base ' + num(j.base) + ' °C &middot; <a href="#configEnergy">changer</a></div>';
    if (!haveT) {
      var why = j.source === 'openmeteo'
        ? (om.state === 'error' ? 'Températures indisponibles : Open-Meteo ' + esc(om.error || 'injoignable') + '. La box réessaie toutes les heures.'
                                : 'Températures en cours de lecture auprès d\'Open-Meteo.')
        : 'Pas encore de température de la sonde dans l\'historique.';
      return card(title, help + '<p class="small mb-0">' + why + '</p>' + src);
    }
    var b = help + verdictHtml(j.verdict);
    if (j.verdict) {
      // verdict deja affiche
    } else if (j.compare) {
      var c = j.compare, less = num(c.pct) < 0;
      b += '<div class="mb-2" style="color:' + (less ? C_GOOD : C_BAD) + ';">À météo égale, vous consommez <b>' + pctText(c.pct) + ' de ' +
           (less ? 'moins' : 'plus') + '</b> que l\'an dernier (' + num(c.days) + ' derniers jours).</div>';
    } else if (j.current && j.current.expected != null && !j.weak) {
      var cu = j.current, l2 = num(cu.pct) < 0;
      b += '<div class="mb-2" style="color:' + (l2 ? C_GOOD : C_WARN) + ';">Ce mois-ci, <b>' + pctText(cu.pct) + ' de ' + (l2 ? 'moins' : 'plus') +
           '</b> que prévu avec ce froid (d\'après les 12 derniers mois).</div>';
    }
    if (j.needDays) {
      b += '<div class="small text-muted mb-2">Encore ' + num(j.needDays) + ' jour' + (num(j.needDays) > 1 ? 's' : '') +
           ' de mesures avant les calculs à météo égale.</div>';
    }
    if (j.weak) {
      b += '<div class="small text-muted mb-2">Votre consommation électrique varie peu avec le froid : chauffage au gaz, au bois ou ' +
           'pompe à chaleur peu sollicitée ? Le suivi des DJU reste affiché à titre indicatif.</div>';
    }
    var tiles = [];
    if (j.lastMonth) {
      tiles.push(['DJU de ' + monthLabel(j.lastMonth.m, true), fmt(j.lastMonth.dju, 0),
                  (j.lastMonth.djuLastYear != null ? 'l\'an dernier : ' + fmt(j.lastMonth.djuLastYear, 0) + ' · ' : '') +
                  'plus le chiffre est haut, plus il a fait froid']);
    }
    if (j.fit && !j.weak) {
      tiles.push(['Consommation par DJU', fmt(j.fit.slope, 1) + ' kWh',
                  (j.fitLast ? 'l\'an dernier : ' + fmt(j.fitLast.slope, 1) + ' kWh · ' : '') + 'chauffage pour un degré-jour de froid']);
      if (j.fit.heatShare != null) tiles.push(['Part du chauffage', '≈ ' + fmt(num(j.fit.heatShare) * 100, 0) + ' %',
                                               'le reste, hors chauffage : ' + fmt(j.fit.intercept, 0) + ' kWh par jour']);
    }
    if (tiles.length) {
      b += '<div class="row g-2 mb-1">' + tiles.map(function(t) {
        return '<div class="col"><div class="rounded-3 p-2 h-100" style="background:var(--bs-tertiary-bg);"><div class="small text-muted">' + t[0] + '</div>' +
               '<div class="fs-5 fw-semibold">' + t[1] + '</div>' + (t[2] ? '<div class="small text-muted">' + t[2] + '</div>' : '') + '</div></div>';
      }).join('') + '</div>';
    }
    b += canvas('sv-dju', 190);
    if (j.current) {
      var cm = months.length ? monthLabel(months[months.length - 1].m, true) : 'Mois en cours';
      b += '<div class="small text-muted mt-2">' + cm.charAt(0).toUpperCase() + cm.slice(1) + ' (du 1er à hier) : ' + fmt(j.current.dju, 0) + ' DJU, ' +
           fmt(j.current.kwh, 0) + ' kWh' + (j.current.expected != null && !j.weak ? ' (attendu avec ce froid : ' + fmt(j.current.expected, 0) + ' kWh)' : '') + '.</div>';
    }
    return card(title, b + src, '', true);
  }
  function drawDju(j) {
    if (!j || !j.months || !document.getElementById('sv-dju')) return;
    var labels = [], kwh = [], dju = [], col = [];
    j.months.forEach(function(m) {
      labels.push(monthLabel(m.m));
      kwh.push(num(m.dE) ? num(m.kwh) : null);
      dju.push(num(m.dT) ? num(m.dju) : null);
      // Mois incomplet (debut des mesures, mois en cours) : en clair, sinon il parait plus petit a tort
      col.push(m.partial || num(m.dE) < num(m.days) - 3 ? '#c8d6e5' : C_BLUE);
    });
    makeChart('sv-dju', {
      data: { labels: labels, datasets: [
        { type: 'bar', label: 'Consommation', data: kwh, backgroundColor: col, yAxisID: 'y', order: 1 },
        { type: 'line', label: 'DJU', data: dju, borderColor: '#d35400', backgroundColor: '#d35400', yAxisID: 'y1',
          borderWidth: 2, pointRadius: 2, tension: 0.3, spanGaps: true, order: 0 }
      ] },
      options: {
        plugins: { legend: { display: true, labels: { boxWidth: 10, font: { size: 10 },
                     // Couleur de la legende : celle d'un mois complet, pas celle du premier mois
                     generateLabels: function(ch) {
                       var l = Chart.defaults.plugins.legend.labels.generateLabels(ch);
                       l.forEach(function(it) { if (it.datasetIndex === 0) { it.fillStyle = C_BLUE; it.strokeStyle = C_BLUE; } });
                       return l;
                     } } },
                   tooltip: { callbacks: { label: function(c) {
                     var m = j.months[c.dataIndex] || {}, t = c.dataset.label + ' : ' + fmt(c.parsed.y, 0) + (c.datasetIndex ? ' DJU' : ' kWh');
                     if (!c.datasetIndex && num(m.dE) < num(m.days)) t += ' (' + num(m.dE) + ' jour' + (num(m.dE) > 1 ? 's' : '') + ' mesuré' + (num(m.dE) > 1 ? 's' : '') + ' sur ' + num(m.days) + ')';
                     return t;
                   } } } },
        scales: { y: { title: { display: true, text: 'kWh', font: { size: 10 } } },
                  y1: { position: 'right', beginAtZero: true, grid: { drawOnChartArea: false }, ticks: { font: { size: 10 } },
                        title: { display: true, text: 'DJU', font: { size: 10 } } } }
      }
    });
  }

  function baseCard(b) {
    if (!b) return '';
    var h = b.hour != null ? ' (heure la plus calme : ' + b.hour + ' h)' : '';
    return card('Consommation de fond',
      '<div class="fs-5 fw-semibold mb-1">' + fmt(b.w, 0) + ' W</div>' +
      '<p class="mb-1">' + esc(b.text) + '</p>' +
      '<div class="small text-muted">' + fmt(b.kwhYear, 0) + ' kWh / an' +
        (b.eurYear != null ? ', environ ' + eur(b.eurYear, 0) + ' / an' : '') + h + '</div>' +
      (b.hours && b.hours.length ? canvas('sv-base') +
        '<div class="small text-muted mt-1"><span style="color:' + C_GOOD + ';">■</span> heure la plus calme' +
        (b.hours.some(function(x) { return num(x[2]) > 0; }) ? ' · <span style="color:#f1c40f;">■</span> heures avec production' : '') +
        '</div>' : ''));
  }

  function drawBase(b) {
    if (!b || !b.hours || !b.hours.length) return;
    var labels = [], data = [], colors = [];
    b.hours.forEach(function(x) {
      labels.push(x[0] + ' h');
      data.push(num(x[1]));
      colors.push(x[0] === b.hour ? C_GOOD : (num(x[2]) > 0 ? '#f7dc6f' : C_BAR));
    });
    makeChart('sv-base', {
      data: { labels: labels, datasets: [
        { type: 'bar', label: 'Consommation', data: data, backgroundColor: colors, order: 1 },
        refLine('Consommation de fond', num(b.w), labels.length, C_GOOD, [5, 4])
      ] },
      options: { scales: { x: { ticks: { maxRotation: 0, autoSkip: true, maxTicksLimit: 8 } } },
                 plugins: { tooltip: { callbacks: { label: function(c) { return c.dataset.label + ' : ' + fmt(c.parsed.y, 0) + ' Wh'; } } } } }
    });
  }

  function subCard(s) {
    if (!s) return '';
    var c = s.tight ? C_WARN : (s.suggestedKva ? C_GOOD : C_BLUE);
    var meta = [];
    // Plus fort appel au sens du compteur (son filtre de coupure) ; le pic
    // instantane n'est qu'une information : quelques secondes ne font pas couper
    if (s.peakVA) meta.push('plus fort appel ' + fmt(s.peakVA / 1000, 1) + ' kVA');
    else if (s.oldPeakVA) meta.push('plus fort appel ' + fmt(s.oldPeakVA / 1000, 1) + ' kVA (ancien calcul)');
    if (s.instantVA) meta.push('pic instantané ' + fmt(s.instantVA / 1000, 1) + ' kVA');
    if (s.phasePeakVA) meta.push('phase la plus chargée ' + fmt(s.phasePeakVA / 1000, 1) + ' / ' + fmt(s.phaseLimitVA / 1000, 1) + ' kVA');
    if (s.days30Over80 != null) meta.push(s.days30Over80 + ' j sur 30 au-dessus de 80 %');
    meta.push(s.days + ' j observés');
    return card('Abonnement',
      '<div class="fs-5 fw-semibold mb-1" style="color:' + c + ';">' + s.kva + ' kVA' +
        (s.suggestedKva ? ' → ' + s.suggestedKva + ' kVA' : '') + '</div>' +
      '<p class="mb-1">' + esc(s.text) + '</p><div class="small text-muted">' + meta.join(' · ') + '</div>' +
      (s.months && s.months.length && s.limitVA ? canvas('sv-sub') : ''));
  }

  function drawSub(s) {
    if (!s || !s.months || !s.months.length || !s.limitVA) return;
    var lim = num(s.limitVA) / 1000, labels = [], data = [], colors = [], anyOld = false;
    s.months.forEach(function(x) {
      var p = String(x[0]).split('-');
      labels.push((MONTHS_S[Number(p[1]) - 1] || x[0]) + ' ' + String(p[0]).slice(2));
      var v = num(x[1]) / 1000;
      data.push(v);
      // x[2] : mois mesure avant le calcul au sens du Linky (moyenne 1 min, surestimee)
      if (x[2]) { anyOld = true; colors.push(C_OLD); return; }
      colors.push(v >= lim * 0.9 ? C_BAD : (v >= lim * 0.8 ? C_WARN : C_BLUE));
    });
    var n = labels.length, what = s.basis === 'phase' ? 'Limite par phase' : 'Abonnement';
    makeChart('sv-sub', {
      data: { labels: labels, datasets: [
        { type: 'bar', label: anyOld ? 'Plus fort appel (gris : ancien calcul)' : 'Plus fort appel', data: data, backgroundColor: colors, order: 1 },
        refLine('Coupure', lim * 1.3, n, C_BAD, [2, 3]),
        refLine(what, lim, n, C_BAD),
        refLine('80 %', lim * 0.8, n, C_WARN, [4, 4])
      ] },
      options: { plugins: { legend: { display: true, labels: { boxWidth: 10, font: { size: 10 } } },
                 tooltip: { callbacks: { label: function(c) { return c.dataset.label + ' : ' + fmt(c.parsed.y, 1) + ' kVA'; } } } },
                 scales: { y: { suggestedMax: lim * 1.35, title: { display: true, text: 'kVA', font: { size: 10 } } } } }
    });
  }

  function tariffsCard(t) {
    if (!t) return '';
    if (t.needDays) {
      return card('Tarif réglementé : quelle option ?', '<p class="mb-0 text-muted">' + esc(t.text) + '</p>', '', true);
    }
    function rows(list, yearly) {
      return (list || []).map(function(o) {
        // Periode : la moins chere sur ces jours (peut differer du gagnant sur un an)
        var best = o.option === (yearly ? t.cheapest : (t.cheapestPeriod || t.cheapest)), cur = o.option === t.current;
        return '<tr' + (best ? ' class="table-success"' : '') + '><td>' + esc(o.label) + (cur ? ' <span class="badge bg-secondary">actuelle</span>' : '') +
               '<div class="small text-muted">' + o.kva + ' kVA</div></td>' +
               '<td class="text-end">' + eur(o.energy, yearly ? 0 : 2) + '</td><td class="text-end">' + eur(o.subscription, yearly ? 0 : 2) + '</td>' +
               '<td class="text-end fw-semibold">' + eur(o.total, yearly ? 0 : 2) + '</td></tr>';
      }).join('');
    }
    function table(title, list, yearly) {
      return '<div class="small text-muted mt-2">' + title + '</div>' +
             '<div class="table-responsive"><table class="table table-sm align-middle mb-1"><thead><tr><th>Option</th>' +
             '<th class="text-end">Énergie</th><th class="text-end">Abonnement</th><th class="text-end">Total</th></tr></thead><tbody>' +
             rows(list, yearly) + '</tbody></table></div>';
    }
    var share = Math.round(num(t.offPeakShare) * 100);
    var notes = [share + ' % en heures creuses (' + (t.offPeakSource === 'index' ? 'index du compteur' : 'mesuré de 22 h à 6 h') + ')'];
    if (t.redDays || t.whiteDays) notes.push(t.redDays + ' jour(s) rouge(s), ' + t.whiteDays + ' blanc(s)');
    if (t.colorsKnown < t.days) notes.push('couleur Tempo inconnue pour ' + (t.days - t.colorsKnown) + ' jour(s) : moyenne de saison');
    notes.push('sur un an : ' + (t.seasonMeasured ? 'couleurs de la dernière saison' : '22 rouges, 43 blancs, 300 bleus'));
    notes.push('grille du ' + esc(t.gridFrom) + (t.gridOutdated ? ' (à mettre à jour)' : ''));
    var graphs =
      '<div class="row g-3 align-items-center mt-1">' +
        '<div class="col-md-8"><div class="small text-muted">Coût estimé sur un an</div>' +
          '<div style="position:relative;height:' + (40 + 34 * (t.year || []).length) + 'px;"><canvas id="sv-tariffs"></canvas></div></div>' +
        '<div class="col-md-4"><div class="small text-muted text-center">Heures creuses / pleines</div>' +
          '<div style="position:relative;height:130px;"><canvas id="sv-offpeak"></canvas></div></div>' +
      '</div>';
    return '<div class="col-12"><div class="card shadow-sm"><div class="card-body">' +
             '<h6 class="card-title text-uppercase text-muted small mb-2">Tarif réglementé : quelle option ?</h6>' +
             (t.text ? '<p class="mb-1 fw-semibold">' + esc(t.text) + '</p>' : '') + graphs +
             '<div class="row"><div class="col-lg-6">' + table('Sur les ' + t.days + ' derniers jours', t.period, false) + '</div>' +
             '<div class="col-lg-6">' + table('Estimation sur un an', t.year, true) + '</div></div>' +
             '<div class="small text-muted">' + notes.join(' · ') + '</div>' +
             (t.gridOutdated ? '<div class="alert alert-warning small py-1 mt-2 mb-0">La grille tarifaire a plus de 7 mois : les prix ont peut-être changé (1er février, 1er août).</div>' : '') +
           '</div></div></div>';
  }

  function drawTariffs(t) {
    if (!t || t.needDays || !t.year || !t.year.length) return;
    var labels = t.year.map(function(o) {
      return o.label + (o.option === t.current ? ' (actuelle)' : '') + (o.option === t.cheapest ? ' ★' : '');
    });
    makeChart('sv-tariffs', {
      type: 'bar',
      data: { labels: labels, datasets: [
        { label: 'Énergie', data: t.year.map(function(o) { return num(o.energy); }),
          backgroundColor: t.year.map(function(o) { return o.option === t.cheapest ? C_GOOD : C_BLUE; }) },
        { label: 'Abonnement', data: t.year.map(function(o) { return num(o.subscription); }), backgroundColor: '#aab7b8' }
      ] },
      options: { indexAxis: 'y',
                 plugins: { legend: { display: true, position: 'bottom', labels: { boxWidth: 10, font: { size: 10 } } },
                            tooltip: { callbacks: { label: function(c) { return c.dataset.label + ' : ' + eur(c.parsed.x, 0); } } } },
                 scales: { x: { stacked: true, grid: { display: true }, ticks: { callback: function(v) { return fmt(v, 0) + ' €'; } } },
                           y: { stacked: true, grid: { display: false } } } }
    });
    var share = Math.max(0, Math.min(1, num(t.offPeakShare)));
    makeChart('sv-offpeak', {
      type: 'doughnut',
      data: { labels: ['Heures creuses', 'Heures pleines'],
              datasets: [{ data: [Math.round(share * 100), 100 - Math.round(share * 100)], backgroundColor: [C_GOOD, '#d5dbdb'], borderWidth: 0 }] },
      options: { cutout: '60%', scales: { x: { display: false }, y: { display: false } },
                 plugins: { legend: { display: true, position: 'bottom', labels: { boxWidth: 10, font: { size: 10 } } },
                            tooltip: { callbacks: { label: function(c) { return c.label + ' : ' + c.parsed + ' %'; } } } } }
    });
  }

  // Seul le dernier affichage dessine ses graphes : deux reponses rapprochees
  // visaient sinon le meme canvas
  var renderGen = 0;
  function render(d) {
    var gen = ++renderGen;
    destroyCharts();
    var now = weatherCard(d.weather, d.costPerHour) + riskCard(d.cutRisk) + baseCard(d.baseLoad);
    var conso = monthCard(d.month) + djuCard(d.dju);
    var contract = subCard(d.subscription) + tariffsCard(d.tariffs);
    var none = '<div class="col-12"><p class="text-muted">Pas encore de conseil : il faut un ZLinky configuré dans ' +
               '<a href="#configEnergy">Config Énergie</a> et quelques heures de mesures.</p></div>';
    $('#sv-now').html(now || none);
    $('#sv-conso').html(conso || none);
    $('#sv-contract').html(contract);
    // Pastille : un conseil attend dans un onglet ferme
    var s = d.subscription || {}, t = d.tariffs || {}, m = d.month || {}, v = (d.dju && d.dju.verdict) || {};
    tabDot('contract', !!(s.tight || s.suggestedKva) || (t.cheapest && t.current && t.cheapest !== t.current && num(t.savingYear) >= 20));
    tabDot('conso', (num(m.budget) > 0 && num(m.projected) > num(m.budget)) || (!v.weak && num(v.habitsPct) >= 3));
    loadChartLib().then(function() {
      if (gen !== renderGen) return;
      drawMonth(d.month);
      drawBase(d.baseLoad);
      drawSub(d.subscription);
      drawTariffs(d.tariffs);
      drawDju(d.dju);
      drawVerdict(d.dju && d.dju.verdict);
    }, function() {});
  }

  function load() {
    return $.getJSON('/api/energy/advice').then(render, function() {
      $('#sv-now').html('<div class="col-12"><div class="alert alert-warning">Conseils indisponibles.</div></div>');
    });
  }

  // ---------------------------------------------------------------- onglets
  var TABS = [['now', 'En ce moment'], ['conso', 'Consommation'], ['contract', 'Contrat et facture']];
  var curTab = 'now';
  function tabDot(key, on) {
    $('#sv-tab-' + key + ' .sv-dot').toggle(!!on && key !== curTab);
  }
  function showTab(key, keepUrl) {
    if (!TABS.some(function(t) { return t[0] === key; })) key = 'now';
    curTab = key;
    TABS.forEach(function(t) {
      $('#sv-tab-' + t[0]).toggleClass('active', t[0] === key);
      $('#sv-pane-' + t[0]).toggle(t[0] === key);
    });
    $('#sv-tab-' + key + ' .sv-dot').hide();
    // Graphes d'un panneau qui etait masque : taille recalculee
    charts.forEach(function(c) { try { c.resize(); } catch (e) {} });
    if (!keepUrl && window.history && history.replaceState) history.replaceState(null, '', '#savings?tab=' + key);
  }

  function page() {
    destroyCharts();
    var tabs = TABS.map(function(t) {
      return '<li class="nav-item"><button type="button" class="nav-link" id="sv-tab-' + t[0] + '" data-tab="' + t[0] + '">' + t[1] +
             '<span class="sv-dot rounded-circle ms-2" style="display:none;width:8px;height:8px;background:' + C_BAD +
             ';vertical-align:2px;" title="Conseil à voir"></span></button></li>';
    }).join('');
    A.setContent(
      '<div class="container py-4">' +
        '<div class="d-flex align-items-center mb-3"><h4 class="mb-0">Économies</h4>' +
          '<a class="btn btn-sm btn-outline-dark ms-auto" href="#energy">Tableau de bord</a></div>' +
        '<p class="text-muted small">Conseils calculés par la box à partir de ce qu\'elle mesure : les mêmes que dans LiXee-Assist.</p>' +
        '<ul class="nav nav-tabs mt-2 mb-3">' + tabs + '</ul>' +
        '<div id="sv-pane-now"><div class="row g-3" id="sv-now"><div class="col-12 text-muted">Chargement&hellip;</div></div></div>' +
        '<div id="sv-pane-conso" style="display:none;"><div class="row g-3" id="sv-conso"></div></div>' +
        '<div id="sv-pane-contract" style="display:none;"><div class="row g-3" id="sv-contract"></div>' +
          '<div class="row g-3 mt-1" id="bill-box">' + billCard() + '</div></div>' +
      '</div>');
    $('#page-content').off('click.svtab').on('click.svtab', '[data-tab]', function() { showTab($(this).data('tab')); });
    showTab((A.params() || {}).tab || 'now', true);
    load();
    billInit();
    A.pageInterval(load, 60000);
  }

  A.registerPage('savings', page);
})();
