// ============================================================================
// LiXee MatterBridge - Lot 5 : regles et groupes d'actions
//   #configRules           liste des regles (activation, etat, derniere date),
//                          editeur JSON de rules.json (ex-page /rules)
//   #addRule, #editRule?name=   editeur de regle (js/rules_editor.js, charge a
//                          la demande)
//   #configActionGroups    groupes d'actions (HTTP_ACTION_GROUPS_JS de la Box)
// Barre de boutons des groupes, reutilisable par la page Appareils :
//   window.LixeeActionGroups.renderBar(selecteurOuElement)
// API : /api/rules/*, /api/actiongroups/* (components/webserver/web_rules.cpp)
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  var LIXEE_BLUE = '#0F70B7';
  var SPINNER = '<div class="text-center p-3"><div class="spinner-border" role="status"></div></div>';

  var ICON_OK = '<svg xmlns="http://www.w3.org/2000/svg" width="28" height="28" fill="#1bc600" viewBox="0 0 16 16"><path fill-rule="evenodd" d="M2 15.5V2a2 2 0 0 1 2-2h8a2 2 0 0 1 2 2v13.5a.5.5 0 0 1-.74.439L8 13.069l-5.26 2.87A.5.5 0 0 1 2 15.5m8.854-9.646a.5.5 0 0 0-.708-.708L7.5 7.793 6.354 6.646a.5.5 0 1 0-.708.708l1.5 1.5a.5.5 0 0 0 .708 0z"/></svg>';
  var ICON_KO = '<svg xmlns="http://www.w3.org/2000/svg" width="28" height="28" fill="#c60000" viewBox="0 0 16 16"><path fill-rule="evenodd" d="M2 15.5V2a2 2 0 0 1 2-2h8a2 2 0 0 1 2 2v13.5a.5.5 0 0 1-.74.439L8 13.069l-5.26 2.87A.5.5 0 0 1 2 15.5M6.854 5.146a.5.5 0 1 0-.708.708L7.293 7 6.146 8.146a.5.5 0 1 0 .708.708L8 7.707l1.146 1.147a.5.5 0 1 0 .708-.708L8.707 7l1.147-1.146a.5.5 0 0 0-.708-.708L8 6.293z"/></svg>';
  var ICON_WAIT = '<svg xmlns="http://www.w3.org/2000/svg" width="28" height="28" fill="#e67e22" viewBox="0 0 16 16"><path d="M2 1.5a.5.5 0 0 1 .5-.5h11a.5.5 0 0 1 0 1h-1v1a4.5 4.5 0 0 1-2.557 4.06c-.29.139-.443.377-.443.59v.7c0 .213.154.451.443.59A4.5 4.5 0 0 1 12.5 13v1h1a.5.5 0 0 1 0 1h-11a.5.5 0 1 1 0-1h1v-1a4.5 4.5 0 0 1 2.557-4.06c.29-.139.443-.377.443-.59v-.7c0-.213-.154-.451-.443-.59A4.5 4.5 0 0 1 3.5 3V2h-1a.5.5 0 0 1-.5-.5"/></svg>';
  var ICON_EDIT = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" viewBox="0 0 16 16"><path d="M15.502 1.94a.5.5 0 0 1 0 .706L14.459 3.69l-2-2L13.502.646a.5.5 0 0 1 .707 0l1.293 1.293zm-1.75 2.456-2-2L4.939 9.21a.5.5 0 0 0-.121.196l-.805 2.414a.25.25 0 0 0 .316.316l2.414-.805a.5.5 0 0 0 .196-.12l6.813-6.814z"/><path fill-rule="evenodd" d="M1 13.5A1.5 1.5 0 0 0 2.5 15h11a1.5 1.5 0 0 0 1.5-1.5v-6a.5.5 0 0 0-1 0v6a.5.5 0 0 1-.5.5h-11a.5.5 0 0 1-.5-.5v-11a.5.5 0 0 1 .5-.5H9a.5.5 0 0 0 0-1H2.5A1.5 1.5 0 0 0 1 2.5z"/></svg>';
  var ICON_DEL = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" viewBox="0 0 16 16"><path d="M14 1a1 1 0 0 1 1 1v12a1 1 0 0 1-1 1H2a1 1 0 0 1-1-1V2a1 1 0 0 1 1-1zM2 0a2 2 0 0 0-2 2v12a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V2a2 2 0 0 0-2-2z"/><path d="M4.646 4.646a.5.5 0 0 1 .708 0L8 7.293l2.646-2.647a.5.5 0 0 1 .708.708L8.707 8l2.647 2.646a.5.5 0 0 1-.708.708L8 8.707l-2.646 2.647a.5.5 0 0 1-.708-.708L7.293 8 4.646 5.354a.5.5 0 0 1 0-.708"/></svg>';
  var ICON_PLUS = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" viewBox="0 0 16 16"><path d="M8 15A7 7 0 1 1 8 1a7 7 0 0 1 0 14m0 1A8 8 0 1 0 8 0a8 8 0 0 0 0 16"/><path d="M8 4a.5.5 0 0 1 .5.5v3h3a.5.5 0 0 1 0 1h-3v3a.5.5 0 0 1-1 0v-3h-3a.5.5 0 0 1 0-1h3v-3A.5.5 0 0 1 8 4"/></svg>';
  var ICON_CODE = '<svg xmlns="http://www.w3.org/2000/svg" width="16" height="16" fill="currentColor" viewBox="0 0 16 16"><path d="M5.854 4.854a.5.5 0 1 0-.708-.708l-3.5 3.5a.5.5 0 0 0 0 .708l3.5 3.5a.5.5 0 0 0 .708-.708L2.707 8l3.147-3.146zm4.292 0a.5.5 0 0 1 .708-.708l3.5 3.5a.5.5 0 0 1 0 .708l-3.5 3.5a.5.5 0 0 1-.708-.708L13.293 8l-3.147-3.146z"/></svg>';

  // Styles des groupes d'actions (page de configuration et barre de boutons)
  function ensureStyle() {
    if (document.getElementById('lixee-ag-style')) return;
    var css =
      '.ag-card{background:var(--bs-body-bg);border-radius:12px;box-shadow:0 2px 8px rgba(0,0,0,.08);padding:16px;margin-bottom:14px}' +
      '.ag-row{display:flex;align-items:center;gap:10px;flex-wrap:wrap}' +
      '.ag-chip{color:#fff;padding:8px 14px;border-radius:8px;font-weight:600;display:inline-flex;align-items:center;gap:8px}' +
      '.ag-act{background:var(--bs-tertiary-bg);border:1px solid var(--bs-border-color);border-radius:8px;padding:10px;margin-bottom:8px}' +
      '.ag-muted{color:var(--bs-secondary-color);font-size:13px}' +
      '.ag-badge{display:inline-flex;align-items:center;justify-content:center;width:26px;height:26px;border-radius:7px;background:var(--bs-body-bg);flex-shrink:0}' +
      '.ag-badge svg{width:18px;height:18px;fill:' + LIXEE_BLUE + '}' +
      '.ag-ico{font-size:16px;line-height:1}' +
      '.ag-btn{border:none;color:#fff;padding:10px 18px;border-radius:8px;font-size:14px;font-weight:600;cursor:pointer;display:inline-flex;align-items:center;gap:8px;box-shadow:0 2px 6px rgba(0,0,0,.12);transition:transform .15s,filter .15s}' +
      '.ag-btn:hover{filter:brightness(1.08);transform:translateY(-1px)}' +
      '.ag-btn:disabled{opacity:.6;cursor:default;transform:none}' +
      '.ag-btn.ok{background:#198754!important}.ag-btn.ko{background:#dc3545!important}' +
      '.ag-namegrp{display:flex;gap:6px;align-items:stretch}' +
      '.ag-iconbtn{width:44px;min-width:44px;border:1px solid #ced4da;border-radius:6px;background:var(--bs-body-bg);display:inline-flex;align-items:center;justify-content:center;cursor:pointer;padding:0;font-size:22px;color:#adb5bd}' +
      '.ag-iconbtn:hover{border-color:' + LIXEE_BLUE + ';background:rgba(13,110,253,.08)}.ag-iconbtn.empty{border-style:dashed}' +
      '.ag-iconbtn svg{width:24px;height:24px;fill:' + LIXEE_BLUE + '}' +
      '.agm-back{position:fixed;inset:0;background:rgba(0,0,0,.45);display:flex;align-items:center;justify-content:center;z-index:2000;padding:16px}' +
      '.agm{background:var(--bs-body-bg);border-radius:12px;width:100%;max-width:560px;max-height:85vh;display:flex;flex-direction:column;box-shadow:0 10px 30px rgba(0,0,0,.25)}' +
      '.agm-head{display:flex;align-items:center;justify-content:space-between;padding:14px 18px;border-bottom:1px solid var(--bs-border-color);font-weight:600}' +
      '.agm-body{overflow:auto;padding:4px 18px 18px}' +
      '.agm-cat{font-size:11px;color:var(--bs-secondary-color);text-transform:uppercase;letter-spacing:.04em;margin:14px 0 6px}' +
      '.agm-grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(48px,1fr));gap:8px}' +
      '.agm-ic{height:48px;border:1px solid var(--bs-border-color);background:var(--bs-body-bg);border-radius:10px;cursor:pointer;display:flex;align-items:center;justify-content:center;padding:0;font-size:20px;color:#adb5bd}' +
      '.agm-ic:hover{background:rgba(13,110,253,.08);border-color:' + LIXEE_BLUE + '}.agm-ic.sel{border:2px solid ' + LIXEE_BLUE + ';background:rgba(13,110,253,.15)}' +
      '.agm-ic svg{width:26px;height:26px;fill:' + LIXEE_BLUE + '}' +
      '#rules-raw{width:100%;min-height:420px;font-family:Consolas,Monaco,monospace;font-size:13px;line-height:1.5;tab-size:2;background:#1e1e1e;color:#d4d4d4;border:none;padding:12px;border-radius:6px}';
    var st = document.createElement('style');
    st.id = 'lixee-ag-style';
    st.appendChild(document.createTextNode(css));
    document.head.appendChild(st);
  }

  // Catalogue d'icones (js/agicons.js) charge a la demande ; sans lui, les noms
  // d'icones s'affichent en texte.
  function loadIcons() {
    return A.loadScripts(['js/agicons.js']).catch(function() {});
  }

  function agSvg(name) {
    var ic = (typeof AG_ICONS !== 'undefined' && name) ? AG_ICONS[name] : null;
    return ic ? '<svg viewBox="0 0 24 24" aria-hidden="true"><path d="' + esc(ic[2]) + '"/></svg>' : '';
  }

  // Icone d'un groupe : trace SVG du catalogue, ou emoji d'un groupe ancien
  function agIconHtml(icon) {
    if (!icon) return '';
    var s = agSvg(icon);
    return s ? '<span class="ag-badge">' + s + '</span>' : '<span class="ag-ico">' + esc(icon) + '</span>';
  }

  // La couleur finit dans un attribut style : seule une couleur #hex passe
  function safeColor(c) {
    return /^#[0-9a-fA-F]{3,8}$/.test(String(c || '')) ? c : '#0d6efd';
  }

  // ==========================================================================
  // Liste des regles (handleConfigRules)
  // ==========================================================================

  function statusIcon(st) {
    if (st === 1) return '<span title="Vraie">' + ICON_OK + '</span>';
    if (st === 2) return '<span title="En attente du maintien">' + ICON_WAIT + '</span>';
    return '<span title="Fausse">' + ICON_KO + '</span>';
  }

  function triggerText(r) {
    return r.trigger && r.trigger.mode === 'event' ? 'Événement' : 'Minuterie 60 s';
  }

  function renderRules(d) {
    var rules = (d && d.rules) || [];
    var warn = d && d.fileError
      ? '<div class="alert alert-danger">rules.json est illisible : aucune règle n\'est active. Corrigez-le dans l\'éditeur JSON.</div>' : '';
    if (!rules.length) {
      $('#rules-list').html(warn + '<p class="text-muted mb-0">Aucune règle pour l\'instant. « Ajouter une règle » pour en créer une.</p>');
      return;
    }
    var h = warn + '<div class="table-responsive"><table class="table table-striped table-hover align-middle"><thead><tr>' +
      '<th>Nom</th><th style="width:70px">Actif</th><th style="width:60px">État</th><th style="width:160px">Dernière date</th>' +
      '<th style="width:110px">Déclenchement</th><th style="width:110px">Actions</th></tr></thead><tbody>';
    rules.forEach(function(r) {
      var n = esc(r.name);
      h += '<tr data-name="' + n + '">' +
        '<td><span class="rule-name' + (r.enabled ? '' : ' text-muted') + '">' + n + '</span></td>' +
        '<td><div class="form-check form-switch"><input class="form-check-input rule-toggle" type="checkbox"' + (r.enabled ? ' checked' : '') + '></div></td>' +
        '<td class="rule-status">' + statusIcon(r.status) + '</td>' +
        '<td class="rule-date">' + esc(r.lastDate || '') + '</td>' +
        '<td class="small">' + triggerText(r) + '</td>' +
        '<td><a class="btn btn-sm btn-outline-warning me-1" title="Modifier" aria-label="Modifier" href="#editRule?name=' + encodeURIComponent(r.name) + '">' + ICON_EDIT + '</a>' +
        '<button type="button" class="btn btn-sm btn-outline-danger rule-delete" title="Supprimer" aria-label="Supprimer">' + ICON_DEL + '</button></td></tr>';
    });
    $('#rules-list').html(h + '</tbody></table></div>');
  }

  function loadRules() {
    $.getJSON('/api/rules/list').done(renderRules).fail(function(xhr) {
      $('#rules-list').html('<div class="alert alert-danger">' + A.apiErrorMsg(xhr, 'Chargement impossible') + '</div>');
    });
  }

  // Rafraichissement des etats et dates (getRuleStatus de la Box), sans redessiner
  function refreshStatus() {
    if (!$('#rules-list table').length) return;
    $.ajax({ url: '/api/rules/list', dataType: 'json', global: false }).done(function(d) {
      ((d && d.rules) || []).forEach(function(r) {
        var tr = $('#rules-list tr').filter(function() { return $(this).attr('data-name') === r.name; });
        tr.find('.rule-status').html(statusIcon(r.status));
        tr.find('.rule-date').text(r.lastDate || '');
      });
    });
  }

  function rawEditorHtml() {
    return '<div class="card mx-auto shadow-sm mt-4" id="rules-raw-card" style="display:none"><div class="card-body">' +
      '<div class="d-flex justify-content-between align-items-center mb-2 flex-wrap gap-2">' +
        '<h5 class="mb-0">Éditeur JSON (rules.json)</h5>' +
        '<div><button type="button" class="btn btn-sm btn-outline-secondary me-1" id="rules-raw-format">Formater</button>' +
        '<button type="button" class="btn btn-sm btn-outline-secondary me-1" id="rules-raw-reload">Recharger</button>' +
        '<button type="button" class="btn btn-sm btn-primary" id="rules-raw-save">Enregistrer</button></div></div>' +
      '<textarea id="rules-raw" spellcheck="false"></textarea>' +
      '<div class="small mt-2" id="rules-raw-state"></div>' +
      '<div class="form-text">Chaque règle est vérifiée par le pont avant l\'enregistrement ; le fichier est remplacé tel quel.</div>' +
      '</div></div>';
  }

  function validateRaw() {
    var t = $('#rules-raw').val();
    try {
      var j = JSON.parse(t);
      if (!j || !Array.isArray(j.rules)) throw new Error('clé "rules" absente ou pas un tableau');
      $('#rules-raw-state').attr('class', 'small mt-2 text-success').text('JSON valide : ' + j.rules.length + ' règle(s)');
      return j;
    } catch (e) {
      $('#rules-raw-state').attr('class', 'small mt-2 text-danger').text('JSON invalide : ' + e.message);
      return null;
    }
  }

  function loadRaw() {
    $('#rules-raw').val('');
    $.ajax({ url: '/api/rules/raw', dataType: 'text' }).done(function(t) {
      $('#rules-raw').val(t);
      validateRaw();
    }).fail(function(xhr) { A.showAlert('Lecture de rules.json impossible : ' + A.apiErrorMsg(xhr), 'danger'); });
  }

  function pageConfigRules() {
    ensureStyle();
    A.setContent(
      '<div class="container py-4" id="rules-page">' +
        A.uiHeader('Config Règles',
          '<div class="d-flex flex-wrap gap-2">' +
            '<button type="button" class="btn btn-outline-secondary d-inline-flex align-items-center gap-1 ui-btn-ico" id="rules-raw-toggle">' + ICON_CODE + 'Éditeur JSON</button>' +
            '<a href="#addRule" class="btn btn-primary d-inline-flex align-items-center gap-1 ui-btn-ico">' + ICON_PLUS + 'Ajouter une règle</a></div>') +
        '<div class="card mx-auto shadow-sm"><div class="card-body"><div id="rules-list">' + SPINNER + '</div></div></div>' +
        rawEditorHtml() +
      '</div>');
    var page = $('#rules-page');

    page.on('change', '.rule-toggle', function() {
      var cb = this, tr = $(cb).closest('tr'), name = tr.attr('data-name');
      A.postJSON('/api/rules/toggle', { name: name, enabled: cb.checked }).done(function() {
        tr.find('.rule-name').toggleClass('text-muted', !cb.checked);
      }).fail(function(xhr) {
        cb.checked = !cb.checked;
        A.showAlert('Erreur : ' + A.apiErrorMsg(xhr), 'danger');
      });
    });
    page.on('click', '.rule-delete', function() {
      var name = $(this).closest('tr').attr('data-name');
      if (!confirm('Voulez-vous vraiment supprimer la règle "' + name + '" ?')) return;
      A.postJSON('/api/rules/delete', { name: name }).done(function() {
        A.showAlert('Règle supprimée');
        loadRules();
      }).fail(function(xhr) { A.showAlert('Erreur lors de la suppression : ' + A.apiErrorMsg(xhr), 'danger'); });
    });

    page.on('click', '#rules-raw-toggle', function() {
      var card = $('#rules-raw-card');
      card.toggle();
      if (card.is(':visible')) loadRaw();
    });
    page.on('input', '#rules-raw', validateRaw);
    page.on('click', '#rules-raw-reload', loadRaw);
    page.on('click', '#rules-raw-format', function() {
      var j = validateRaw();
      if (j) $('#rules-raw').val(JSON.stringify(j, null, 2));
    });
    page.on('click', '#rules-raw-save', function() {
      if (!validateRaw()) { A.showAlert('JSON invalide : correction nécessaire avant l\'enregistrement', 'danger'); return; }
      $.ajax({ url: '/api/rules/raw', method: 'POST', contentType: 'application/json', data: $('#rules-raw').val() })
        .done(function() { A.showAlert('rules.json enregistré'); loadRules(); })
        .fail(function(xhr) { A.showAlert('Erreur : ' + A.apiErrorMsg(xhr), 'danger'); });
    });

    loadRules();
    A.pageInterval(refreshStatus, 15000);
  }

  // ==========================================================================
  // Editeur de regle (rules_editor.js charge a la demande)
  // ==========================================================================

  function openEditor(mode) {
    A.setContent(SPINNER);
    A.loadScripts(['js/rules_editor.js']).then(function() {
      window.RulesEditor.open(mode, A.params().name || '');
    }).catch(function() {
      A.setContent('<div class="container p-4"><div class="alert alert-danger">Chargement de l\'éditeur impossible.</div></div>');
    });
  }

  // ==========================================================================
  // Action "Requete HTTP (webhook)" : champs partages par l'editeur de regles
  // (rules_editor.js) et l'editeur de groupes. window.LixeeWebhook
  // ==========================================================================

  // [libelle, methode, URL, en-tetes, corps (regle), corps (groupe : ni {device} ni {value})]
  var WH_TEMPLATES = {
    ha: ['Home Assistant (webhook)', 'POST', 'http://homeassistant.local:8123/api/webhook/lixee-box', '',
      '{"rule":"{rule}","device":"{device}","value":"{value}"}', '{"group":"{rule}","date":"{date}","time":"{time}"}'],
    ntfy: ['ntfy', 'POST', 'https://ntfy.sh/mon-sujet?title={rule}', '', '{device} : {value} ({time})',
      'Groupe {rule} déclenché ({time})'],
    jeedom: ['Jeedom (scénario)', 'GET', 'http://jeedom.local/core/api/jeeApi.php?apikey=VOTRE_CLE&type=scenario&id=1&action=start', '', ''],
    custom: ['Personnalisé', 'POST', 'https://', '', '']
  };
  var WH_METHODS = ['GET', 'POST', 'PUT', 'PATCH', 'DELETE'];

  // Corps du modele : variante des groupes s'il y en a une
  function whTplBody(t, group) {
    return group && t[5] !== undefined ? t[5] : t[4];
  }

  function whHost(url) {
    var m = /^[a-z]+:\/\/(?:[^@\/]*@)?([^\/?#]+)/i.exec(url || '');
    return m ? m[1] : (url || '?');
  }

  // groupVars : variables d'un groupe d'actions (pas de conditions)
  function whFieldsHtml(d, groupVars) {
    d = d || {};
    var isNew = !d.url;
    var tpl = isNew ? 'ha' : 'custom';
    if (isNew) {
      var t = WH_TEMPLATES.ha;
      d = { method: t[1], url: t[2], headers: t[3], body: whTplBody(t, groupVars) };
    }
    var vars = groupVars ? '{rule} (nom du groupe) {date} {time} {ts}'
      : '{rule} {date} {time} {ts} {value} {device} {threshold} {value_N} {device_N}';
    var mono = ' style="font-family:var(--bs-font-monospace);font-size:.85em"';
    return '<div class="wh-box"' + (groupVars ? ' data-group="1"' : '') + '>' +
      '<div class="row g-2">' +
        '<div class="col-md-5"><label class="form-label small mb-0">Modèle (pré-remplit les champs)</label>' +
          '<select class="form-select form-select-sm wh-tpl">' +
          Object.keys(WH_TEMPLATES).map(function(k) {
            return '<option value="' + k + '"' + (k === tpl ? ' selected' : '') + '>' + esc(WH_TEMPLATES[k][0]) + '</option>';
          }).join('') + '</select></div>' +
        '<div class="col-md-2"><label class="form-label small mb-0">Méthode</label>' +
          '<select class="form-select form-select-sm wh-method">' +
          WH_METHODS.map(function(m) { return '<option' + (m === (d.method || 'POST').toUpperCase() ? ' selected' : '') + '>' + m + '</option>'; }).join('') +
          '</select></div>' +
        '<div class="col-md-5"><label class="form-label small mb-0">URL</label>' +
          '<input type="text" class="form-control form-control-sm wh-url" maxlength="255" required pattern="https?://.{3,}"' + mono +
          ' value="' + esc(d.url || '') + '" placeholder="https://..."></div>' +
      '</div>' +
      '<div class="row g-2 mt-1">' +
        '<div class="col-md-6"><label class="form-label small mb-0">En-têtes (facultatif, un par ligne)</label>' +
          '<textarea class="form-control form-control-sm wh-hdr" rows="2" maxlength="191"' + mono +
          ' placeholder="Authorization: Bearer ...">' + esc(d.headers || '') + '</textarea>' +
          '<div class="form-text small">Masqués pour l\'IA (MCP) : mettez-y les jetons plutôt que dans l\'URL.</div></div>' +
        '<div class="col-md-6"><label class="form-label small mb-0">Corps (facultatif)</label>' +
          '<textarea class="form-control form-control-sm wh-body" rows="2" maxlength="255"' + mono + '>' + esc(d.body || '') + '</textarea>' +
          '<div class="form-text small">Commence par { ou [ : envoyé en JSON, sinon en texte.</div></div>' +
      '</div>' +
      '<div class="form-text small">Variables : ' + vars + ' (encodées dans l\'URL, échappées dans un corps JSON).</div>' +
      '<div class="d-flex align-items-center gap-2 mt-2">' +
        '<button type="button" class="btn btn-sm btn-outline-secondary wh-test">Tester</button>' +
        '<span class="small text-muted wh-res">Envoie la requête maintenant ({rule} = « test »).</span>' +
      '</div></div>';
  }

  function whCollect(box) {
    return {
      type: 'webhook',
      method: box.find('.wh-method').val() || 'POST',
      url: $.trim(box.find('.wh-url').val() || ''),
      headers: box.find('.wh-hdr').val() || '',
      body: box.find('.wh-body').val() || ''
    };
  }

  function whSummary(a) {
    return 'envoyer <b>' + esc((a.method || 'POST').toUpperCase()) + '</b> à <i>' + esc(whHost(a.url)) + '</i>';
  }

  function whValid(a) {
    return /^https?:\/\/.{3,}/i.test(a.url || '');
  }

  function whTest(box) {
    var res = box.find('.wh-res'), btn = box.find('.wh-test');
    var a = whCollect(box);
    if (!whValid(a)) { res.attr('class', 'small text-danger wh-res').text('URL invalide (http:// ou https:// attendu)'); return; }
    btn.prop('disabled', true);
    res.attr('class', 'small text-muted wh-res').text('Envoi…');
    function show(ok, txt) {
      btn.prop('disabled', false);
      res.attr('class', 'small wh-res ' + (ok ? 'text-success' : 'text-danger')).text(txt);
    }
    A.postJSON('/api/rules/webhook-test', a).done(function(d) {
      var id = d && d.id, tries = 0;
      if (!id) { show(false, 'Réponse inattendue de la box'); return; }
      (function poll() {
        $.getJSON('/api/rules/webhooks', { id: id }).done(function(r) {
          var w = r && r.webhooks && r.webhooks[0];
          if (!w || !w.done) {
            if (++tries > 24) { show(false, 'Pas de résultat après 12 s'); return; }
            setTimeout(poll, 500);
            return;
          }
          var ok = !w.error && w.status >= 200 && w.status < 300;
          var t = w.error ? w.error : 'HTTP ' + w.status + ' en ' + w.ms + ' ms';
          if (w.response) t += ' : ' + String(w.response).replace(/\s+/g, ' ').slice(0, 120);
          show(ok, t);
        }).fail(function() { show(false, 'Résultat illisible'); });
      })();
    }).fail(function(xhr) { show(false, A.apiErrorMsg(xhr, 'envoi impossible')); });
  }

  // Evenements delegues sur un conteneur (formulaire de regle, page des groupes)
  function whBind(container, onChange) {
    container.on('change', '.wh-tpl', function() {
      var box = $(this).closest('.wh-box'), t = WH_TEMPLATES[$(this).val()];
      if (!t) return;
      box.find('.wh-method').val(t[1]);
      box.find('.wh-url').val(t[2]);
      box.find('.wh-hdr').val(t[3]);
      box.find('.wh-body').val(whTplBody(t, box.data('group')));
      box.find('.wh-res').attr('class', 'small text-muted wh-res').text('Envoie la requête maintenant ({rule} = « test »).');
      if (onChange) onChange(box);
    });
    container.on('click', '.wh-test', function() { whTest($(this).closest('.wh-box')); });
    if (onChange) {
      container.on('change input', '.wh-method, .wh-url, .wh-hdr, .wh-body', function() { onChange($(this).closest('.wh-box')); });
    }
  }

  window.LixeeWebhook = { fieldsHtml: whFieldsHtml, collect: whCollect, summary: whSummary, valid: whValid, bind: whBind };

  // ==========================================================================
  // Variables virtuelles : champs partages (declencheur, condition et action
  // des regles, action des groupes) et page Config > Variables. window.LixeeVars
  // ==========================================================================
  var VAR_TYPES = [['switch', 'Interrupteur'], ['number', 'Nombre'], ['list', 'Liste'], ['text', 'Texte'], ['button', 'Bouton']];
  var V = { list: [] };

  function vLoad(cb) {
    $.ajax({ url: '/api/variables/list', dataType: 'json', global: false })
      .done(function(r) { V.list = (r && r.variables) || []; })
      .always(function() { if (cb) cb(V.list); });
  }
  function vFind(name) {
    var n = String(name || '').toLowerCase();
    for (var i = 0; i < V.list.length; i++) if (V.list[i].name.toLowerCase() === n) return V.list[i];
    return null;
  }
  function vOpt(list, sel) {
    return list.map(function(o) {
      return '<option value="' + esc(o[0]) + '"' + (String(o[0]) === String(sel) ? ' selected' : '') + '>' + o[1] + '</option>';
    }).join('');
  }
  function vNames(sel, filter) {
    var h = '<option value="">-- variable --</option>', known = !sel;
    V.list.forEach(function(v) {
      if (filter && !filter(v)) return;
      if (v.name === sel) known = true;
      h += '<option value="' + esc(v.name) + '"' + (v.name === sel ? ' selected' : '') + '>' + esc(v.name) + '</option>';
    });
    if (!known) h += '<option value="' + esc(sel) + '" selected>' + esc(sel) + ' (absente)</option>';
    return h;
  }
  function vTypeLabel(t) { for (var i = 0; i < VAR_TYPES.length; i++) if (VAR_TYPES[i][0] === t) return VAR_TYPES[i][1]; return t; }
  function vShown(v, val) {
    if (!v) return val;
    if (v.type === 'switch') return val === '1' ? 'Activé' : 'Désactivé';
    if (v.type === 'number') return val + (v.unit ? ' ' + v.unit : '');
    return val;
  }
  // "{var:Nom}" : valeur prise dans une autre variable ('' sinon)
  function vRef(val) { var m = /^\s*\{var:(.+)\}\s*$/.exec(String(val || '')); return m ? m[1] : ''; }
  function vValueInput(v, val) {
    var ref = vRef(val), extra = ref ? [[val, 'Variable ' + esc(ref)]] : [];
    if (!v) return '<input type="text" class="form-control form-control-sm v-val" value="' + esc(val || '') + '">';
    if (v.type === 'switch') return '<select class="form-select form-select-sm v-val">' + vOpt([['1', 'Activé'], ['0', 'Désactivé']].concat(extra), val === undefined || val === '' ? '1' : val) + '</select>';
    if (v.type === 'list') return '<select class="form-select form-select-sm v-val">' + vOpt((v.options || []).map(function(o) { return [o, esc(o)]; }).concat(extra), val) + '</select>';
    if (v.type === 'number') {
      return '<div class="input-group input-group-sm"><input type="text" class="form-control v-val" value="' + esc(val !== undefined && val !== '' ? val : v.value) + '" required>' +
        (v.unit ? '<span class="input-group-text">' + esc(v.unit) + '</span>' : '') + '</div>';
    }
    return '<input type="text" class="form-control form-control-sm v-val" maxlength="63" value="' + esc(val || '') + '">';
  }
  var V_OPS_EQ = [['==', '='], ['!=', '&ne;']];
  var V_OPS_NUM = [['==', '='], ['!=', '&ne;'], ['<', '&lt;'], ['<=', '&le;'], ['>', '&gt;'], ['>=', '&ge;']];
  var V_OP_TXT = { '==': '=', '!=': '≠', '<': '<', '<=': '≤', '>': '>', '>=': '≥' };

  function vCondInner(d) {
    var v = vFind(d['var']);
    var ops = v && v.type === 'number' ? V_OPS_NUM : V_OPS_EQ;
    return '<div class="col-md-5"><label class="form-label small">Variable</label><select class="form-select form-select-sm v-name" required>' +
        vNames(d['var'] || '', function(x) { return x.type !== 'button'; }) + '</select></div>' +
      '<div class="col-md-2"><label class="form-label small">Op.</label><select class="form-select form-select-sm v-op">' + vOpt(ops, d.operator || '==') + '</select></div>' +
      '<div class="col-md-5"><label class="form-label small">Valeur</label>' + vValueInput(v, d.value) + '</div>';
  }
  function vCondHtml(d) { return '<div class="row g-2 v-box" data-vmode="cond">' + vCondInner(d || {}) + '</div>'; }
  function vCondCollect(box) {
    var val = box.find('.v-val').val();
    return { 'var': box.find('.v-name').val() || '', operator: box.find('.v-op').val() || '==', value: val === undefined || val === null ? '' : String(val) };
  }
  function vCondText(c) {
    var ref = vRef(c.value);
    return 'la variable <b>' + esc(c['var'] || '?') + '</b> ' + esc(V_OP_TXT[c.operator] || c.operator || '=') + ' <b>' + esc(ref ? 'la variable ' + ref : vShown(vFind(c['var']), c.value || '?')) + '</b>';
  }

  function vActOps(v) {
    if (!v) return [['set', 'Fixer']];
    switch (v.type) {
      case 'switch': return [['on', 'Activer'], ['off', 'Désactiver'], ['toggle', 'Basculer'], ['set', 'Fixer à']];
      case 'number': return [['set', 'Fixer à'], ['inc', 'Augmenter de'], ['dec', 'Diminuer de']];
      case 'button': return [['press', 'Appuyer']];
      default: return [['set', 'Mettre à']];
    }
  }
  function vActInner(d) {
    var v = vFind(d['var']);
    var ops = vActOps(v);
    var op = d.op && ops.some(function(o) { return o[0] === d.op; }) ? d.op : ops[0][0];
    var valHtml = '';
    if (op === 'inc' || op === 'dec') {
      valHtml = '<input type="text" class="form-control form-control-sm v-val" placeholder="' + esc(v ? String(v.step) : '1') + ' (un pas)" value="' + esc(d.value || '') + '">';
    } else if (op === 'set') {
      valHtml = v && v.type === 'text'
        ? '<input type="text" class="form-control form-control-sm v-val" maxlength="255" value="' + esc(d.value || '') + '" placeholder="{device} : {value}">'
        : vValueInput(v, d.value);
    }
    return '<div class="col-md-5"><label class="form-label small">Variable</label><select class="form-select form-select-sm v-name" required>' + vNames(d['var'] || '') + '</select></div>' +
      '<div class="col-md-3"><label class="form-label small">Opération</label><select class="form-select form-select-sm v-op">' + vOpt(ops, op) + '</select></div>' +
      (valHtml ? '<div class="col-md-4"><label class="form-label small">Valeur</label>' + valHtml + '</div>' : '');
  }
  function vActHtml(d) { return '<div class="row g-2 v-box" data-vmode="act">' + vActInner(d || {}) + '</div>'; }
  function vActCollect(box) {
    var val = box.find('.v-val').val();
    return { type: 'variable', 'var': box.find('.v-name').val() || '', op: box.find('.v-op').val() || 'set',
             value: val === undefined || val === null ? '' : String(val) };
  }
  function vActText(a) {
    var v = vFind(a['var']), n = '<b>' + esc(a['var'] || '?') + '</b>';
    switch (a.op) {
      case 'on': return 'activer la variable ' + n;
      case 'off': return 'désactiver la variable ' + n;
      case 'toggle': return 'basculer la variable ' + n;
      case 'inc': return 'augmenter la variable ' + n + (a.value ? ' de ' + esc(a.value) : '');
      case 'dec': return 'diminuer la variable ' + n + (a.value ? ' de ' + esc(a.value) : '');
      case 'press': return 'appuyer sur la variable ' + n;
      default: return 'mettre la variable ' + n + ' à <b>' + esc(vShown(v, a.value || '')) + '</b>';
    }
  }
  function vBind(container, onChange) {
    container.on('change', '.v-box .v-name, .v-box .v-op', function() {
      var box = $(this).closest('.v-box'), mode = box.attr('data-vmode');
      var d = mode === 'cond' ? vCondCollect(box) : vActCollect(box);
      if ($(this).hasClass('v-name')) { d.value = ''; d.op = ''; d.operator = ''; }
      else if (mode === 'act') d.value = '';
      box.html(mode === 'cond' ? vCondInner(d) : vActInner(d));
      if (onChange) onChange(box);
    });
    if (onChange) container.on('change input', '.v-box .v-val', function() { onChange($(this).closest('.v-box')); });
  }

  window.LixeeVars = { load: vLoad, all: function() { return V.list; }, ref: vRef, find: vFind, names: vNames, shown: vShown, condHtml: vCondHtml, condCollect: vCondCollect,
                       condText: vCondText, actHtml: vActHtml, actCollect: vActCollect, actText: vActText, bind: vBind };

  // ==========================================================================
  // Action "Thermostat" (editeur des regles, groupes d'actions). window.LixeeThermo
  // ==========================================================================
  var T = { list: [] };
  var T_OPS = [['set', 'Changer la consigne'], ['auto', 'Mode : Auto'], ['on', 'Mode : Marche'], ['off', 'Mode : Arrêt'],
               ['frost', 'Hors-gel : activer'], ['unfrost', 'Hors-gel : quitter']];
  var T_ERR = 'De 5 à 30 °C, par pas de 0,5';

  function tLoad(cb) {
    $.ajax({ url: '/api/thermostats', dataType: 'json', global: false })
      .done(function(r) { T.list = Array.isArray(r) ? r : []; })
      .always(function() { if (cb) cb(T.list); });
  }
  // Zone d'une action : par son identifiant stable, sinon par son nom (regle ecrite a la main)
  function tFind(a) {
    var n = String(a.actionName || '').toLowerCase();
    return T.list.filter(function(z) { return a.zone ? z.uid === Number(a.zone) : n && z.name.toLowerCase() === n; })[0] || null;
  }
  // Probleme d'une action, '' si elle est complete
  function tError(a) {
    if (!a.zone && !a.actionName) return 'choisissez le thermostat';
    if (a.op !== 'set') return '';
    var ref = vRef(a.value);
    if (ref) {
      var v = vFind(ref);
      return v && v.type !== 'button' ? '' : 'la variable « ' + ref + ' » n\'existe pas ou n\'a pas de valeur';
    }
    var s = String(a.value || '').replace(',', '.'), n = parseFloat(s);
    return /^\d+(\.\d+)?$/.test(s) && n >= 5 && n <= 30 && n * 2 === Math.round(n * 2) ? '' : T_ERR;
  }
  function tActHtml(d) {
    d = d || {};
    var z = tFind(d), op = d.op || 'set', isNew = !d.zone && !d.actionName;
    if (isNew && T.list.length === 1) z = T.list[0];
    var h = '<option value="">-- thermostat --</option>';
    T.list.forEach(function(t) {
      h += '<option value="' + t.uid + '"' + (t === z ? ' selected' : '') + '>' + esc(t.name) + (t.enabled ? '' : ' (désactivé)') + '</option>';
    });
    if (!z && !isNew) h += '<option value="' + (Number(d.zone) || 'nom') + '" selected data-n="' + esc(d.actionName || '') + '">' + esc(d.actionName || 'Zone ' + d.zone) + ' (absent)</option>';
    var vars = V.list.filter(function(v) { return v.type !== 'button'; }).map(function(v) {
      return '<option value="' + esc('{var:' + v.name + '}') + '">Variable ' + esc(v.name) + '</option>';
    }).join('');
    var id = 'th-dl-' + (T.seq = (T.seq || 0) + 1);
    return '<div class="row g-2 th-box">' +
      '<div class="col-md-4"><label class="form-label small">Thermostat</label><select class="form-select form-select-sm th-zone" required>' + h + '</select>' +
        (T.list.length ? '' : '<div class="form-text">Aucun thermostat : <a href="#configThermostats">en créer un</a></div>') + '</div>' +
      '<div class="col-md-4"><label class="form-label small">Réglage</label><select class="form-select form-select-sm th-op">' + vOpt(T_OPS, op) + '</select></div>' +
      '<div class="col-md-4 th-valcol"' + (op === 'set' ? '' : ' style="display:none"') + '><label class="form-label small">Consigne</label>' +
        '<div class="input-group input-group-sm"><input type="text" inputmode="decimal" class="form-control th-val" list="' + id + '" maxlength="40" placeholder="20" aria-label="Consigne" value="' + esc(String(d.value || '').replace('.', ',')) + '">' +
        '<span class="input-group-text th-unit"' + (vRef(d.value) ? ' style="display:none"' : '') + '>°C</span></div><datalist id="' + id + '">' + vars + '</datalist>' +
        '<div class="small text-danger th-err" style="display:none"></div></div></div>';
  }
  function tActCollect(box) {
    var o = box.find('.th-zone option:selected'), uid = Number(o.val()) || 0, op = box.find('.th-op').val() || 'set';
    var z = T.list.filter(function(t) { return t.uid === uid; })[0];
    var val = $.trim(box.find('.th-val').val() || '');
    if (!vRef(val)) val = val.replace(',', '.');
    return { type: 'thermostat', zone: uid, actionName: z ? z.name : (o.attr('data-n') || ''), op: op, value: op === 'set' ? val : '' };
  }
  function tActText(a) {
    var z = tFind(a), n = '<i>' + esc(z ? z.name : a.actionName || '?') + '</i>', ref = vRef(a.value);
    switch (a.op) {
      case 'auto': return 'passer le thermostat ' + n + ' en <b>Auto</b>';
      case 'on': return 'passer le thermostat ' + n + ' en <b>Marche</b>';
      case 'off': return 'passer le thermostat ' + n + ' en <b>Arrêt</b>';
      case 'frost': return 'activer le <b>hors-gel</b> de ' + n;
      case 'unfrost': return 'quitter le <b>hors-gel</b> de ' + n;
      default: return 'régler la consigne de ' + n + ' à <b>' + (ref ? 'la variable ' + esc(ref) : esc(String(a.value || '?').replace('.', ',')) + ' °C') + '</b>';
    }
  }
  // Message sous la consigne ; le champ invalide bloque aussi l'enregistrement du formulaire
  function tCheck(box, quiet) {
    var a = tActCollect(box), inp = box.find('.th-val'), e = a.op === 'set' ? tError($.extend({}, a, { zone: 1 })) : '';
    box.find('.th-valcol').toggle(a.op === 'set');
    box.find('.th-unit').toggle(!vRef(a.value));
    if (inp[0]) inp[0].setCustomValidity(e);
    var show = !!e && !quiet;
    inp.toggleClass('is-invalid', show);
    box.find('.th-err').text(show ? e.charAt(0).toUpperCase() + e.slice(1) : '').toggle(show);
    return tError(a);
  }
  function tBind(container, onChange) {
    container.on('change', '.th-box .th-zone, .th-box .th-op, .th-box .th-val', function() {
      var box = $(this).closest('.th-box');
      tCheck(box, !$(this).hasClass('th-val') && box.find('.th-val').val() === '');
      if (onChange) onChange(box);
    });
    container.on('input', '.th-box .th-val', function() {
      var box = $(this).closest('.th-box');
      tCheck(box, !$(this).hasClass('is-invalid'));
      if (onChange) onChange(box);
    });
  }
  window.LixeeThermo = { load: tLoad, actHtml: tActHtml, actCollect: tActCollect, actText: tActText, error: tError, check: tCheck, bind: tBind };

  // --------------------------------------------------------------------------
  // Page Config > Variables
  // --------------------------------------------------------------------------
  var VP = { edit: null, timer: 0 };

  function vControl(v, cls) {
    var n = esc(v.name);
    switch (v.type) {
      case 'switch':
        return '<div class="form-check form-switch m-0"><input class="form-check-input ' + cls + '-sw" type="checkbox" role="switch" data-n="' + n + '"' + (v.value === '1' ? ' checked' : '') + '></div>';
      case 'number':
        return '<div class="input-group input-group-sm" style="width:130px"><input type="number" class="form-control ' + cls + '-num" data-n="' + n + '" min="' + v.min + '" max="' + v.max + '" step="' + v.step + '" value="' + esc(v.value) + '">' +
          (v.unit ? '<span class="input-group-text">' + esc(v.unit) + '</span>' : '') + '</div>';
      case 'list':
        return '<select class="form-select form-select-sm ' + cls + '-sel" data-n="' + n + '" style="width:150px">' + vOpt((v.options || []).map(function(o) { return [o, esc(o)]; }), v.value) + '</select>';
      case 'text':
        return '<input type="text" class="form-control form-control-sm ' + cls + '-txt" data-n="' + n + '" maxlength="63" style="width:190px" value="' + esc(v.value) + '">';
      case 'button':
        return '<button type="button" class="btn btn-sm btn-outline-primary ' + cls + '-btn" data-n="' + n + '">Appuyer</button>';
    }
    return '';
  }
  // Commandes d'une variable (page Variables, carte de la page Synthese)
  function vBindControls(page, cls, after) {
    function set(name, value) {
      A.postJSON('/api/variables/set', { name: name, value: value })
        .done(function() { if (after) after(); })
        .fail(function(xhr) { A.showAlert('Erreur : ' + A.apiErrorMsg(xhr), 'danger'); if (after) after(); });
    }
    page.on('change.' + cls, '.' + cls + '-sw', function() { set($(this).attr('data-n'), this.checked ? '1' : '0'); });
    page.on('change.' + cls, '.' + cls + '-num, .' + cls + '-sel, .' + cls + '-txt', function() { set($(this).attr('data-n'), $(this).val()); });
    page.on('click.' + cls, '.' + cls + '-btn', function() {
      A.postJSON('/api/variables/press', { name: $(this).attr('data-n') })
        .done(function() { A.showAlert('Appui envoyé'); if (after) after(); })
        .fail(function(xhr) { A.showAlert('Erreur : ' + A.apiErrorMsg(xhr), 'danger'); });
    });
  }
  window.LixeeVars.control = vControl;
  window.LixeeVars.bindControls = vBindControls;

  function varsRender() {
    if ($('#vp-list').find(':focus').length) return;      // saisie en cours : pas de redessin
    var h = '';
    if (!V.list.length) h = '<p class="ag-muted">Aucune variable pour l\'instant. Une variable garde une valeur (interrupteur, nombre, liste, texte) ou sert de bouton ; les règles, la page Synthèse, l\'IA, Matter et MQTT la lisent et la modifient.</p>';
    V.list.forEach(function(v, i) {
      var badges = '<span class="badge bg-primary-subtle text-primary-emphasis">' + vTypeLabel(v.type) + '</span>' +
        (v.type === 'number' ? ' <span class="ag-muted small">' + esc(String(v.min)) + ' à ' + esc(String(v.max)) + (v.unit ? ' ' + esc(v.unit) : '') + '</span>' : '') +
        (v.matter ? ' <span class="badge bg-info text-dark">Matter' + (v.matterEp ? ' #' + v.matterEp : '') + '</span>' : '') +
        (v.mqtt ? ' <span class="badge bg-secondary">MQTT</span>' : '') +
        (v.show ? ' <span class="badge bg-light text-dark border">Synthèse</span>' : '') +
        (v.persist || v.type === 'button' ? '' : ' <span class="ag-muted small" title="Valeur non gardée au redémarrage">non gardée</span>');
      h += '<div class="ag-card"><div class="ag-row">' +
        '<div style="flex:1;min-width:180px"><div class="fw-semibold">' + esc(v.name) + '</div><div class="small">' + badges + '</div></div>' +
        vControl(v, 'vp') +
        '<button type="button" class="btn btn-sm btn-outline-primary vp-edit" data-i="' + i + '">Modifier</button> ' +
        '<button type="button" class="btn btn-sm btn-outline-danger vp-del" data-i="' + i + '">Supprimer</button>' +
        '</div></div>';
    });
    $('#vp-list').html(h);
  }

  function varsEditorHtml(v) {
    var isNew = !v.uid;
    function chk(id, on, label, dis) {
      return '<div class="form-check"><input class="form-check-input" type="checkbox" id="' + id + '"' + (on ? ' checked' : '') + (dis ? ' disabled' : '') + '>' +
        '<label class="form-check-label" for="' + id + '">' + label + '</label></div>';
    }
    var t = v.type || 'switch';
    var h = '<h5 class="mb-3">' + (isNew ? 'Nouvelle variable' : 'Modifier « ' + esc(v.name) + ' »') + '</h5>' +
      '<div class="row g-2">' +
        '<div class="col-md-6"><label class="form-label small">Nom</label><input type="text" class="form-control" id="vp-name" maxlength="31" value="' + esc(v.name || '') + '" placeholder="Mode vacances"></div>' +
        '<div class="col-md-6"><label class="form-label small">Type</label><select class="form-select" id="vp-type">' + vOpt(VAR_TYPES, t) + '</select></div>' +
      '</div>';
    if (t === 'number') {
      h += '<div class="row g-2 mt-1">' +
        '<div class="col-3"><label class="form-label small">Min</label><input type="number" step="any" class="form-control" id="vp-min" value="' + esc(v.min !== undefined ? v.min : 0) + '"></div>' +
        '<div class="col-3"><label class="form-label small">Max</label><input type="number" step="any" class="form-control" id="vp-max" value="' + esc(v.max !== undefined ? v.max : 100) + '"></div>' +
        '<div class="col-3"><label class="form-label small">Pas</label><input type="number" step="any" min="0" class="form-control" id="vp-step" value="' + esc(v.step !== undefined ? v.step : 1) + '"></div>' +
        '<div class="col-3"><label class="form-label small">Unité</label><input type="text" class="form-control" id="vp-unit" maxlength="7" value="' + esc(v.unit || '') + '"></div></div>';
    }
    if (t === 'list') {
      h += '<div class="mt-2"><label class="form-label small">Choix (un par ligne)</label><textarea class="form-control" id="vp-opts" rows="3">' +
        esc((v.options || []).join('\n')) + '</textarea></div>';
    }
    if (t !== 'button') {
      var val = v.value !== undefined ? v.value : '';
      var vi = t === 'switch' ? '<select class="form-select" id="vp-value">' + vOpt([['0', 'Désactivé'], ['1', 'Activé']], val || '0') + '</select>'
        : t === 'list' ? '<input type="text" class="form-control" id="vp-value" value="' + esc(val) + '" placeholder="premier choix si vide">'
        : '<input type="' + (t === 'number' ? 'number" step="any' : 'text') + '" class="form-control" id="vp-value" maxlength="63" value="' + esc(val) + '">';
      h += '<div class="mt-2" style="max-width:260px"><label class="form-label small">' + (isNew ? 'Valeur de départ' : 'Valeur') + '</label>' + vi + '</div>';
    }
    var matterOk = t === 'switch' || t === 'button';
    h += '<div class="mt-3">' +
      chk('vp-persist', isNew ? true : v.persist, 'Garder la valeur au redémarrage de la box', t === 'button') +
      chk('vp-show', isNew ? true : v.show, 'Afficher sur la page Synthèse') +
      chk('vp-matter', matterOk && v.matter, 'Publier dans Matter <span class="ag-muted small">(interrupteur : On/Off ; bouton : appui)</span>', !matterOk) +
      chk('vp-mqtt', isNew ? false : v.mqtt, 'Publier en MQTT <span class="ag-muted small">(Home Assistant : appareil « LiXee-Box Variables »)</span>') +
      '</div>' +
      '<div class="d-flex justify-content-end gap-2 mt-3"><button type="button" class="btn btn-outline-secondary" id="vp-cancel">Annuler</button>' +
      '<button type="button" class="btn btn-primary" id="vp-save">Enregistrer</button></div>';
    return h;
  }

  function varsEditorCollect() {
    var v = { name: $.trim($('#vp-name').val()), type: $('#vp-type').val(),
              persist: $('#vp-persist').is(':checked'), show: $('#vp-show').is(':checked'),
              matter: $('#vp-matter').is(':checked') && !$('#vp-matter').prop('disabled'), mqtt: $('#vp-mqtt').is(':checked') };
    if (VP.edit && VP.edit.uid) v.uid = VP.edit.uid;
    if ($('#vp-value').length) v.value = String($('#vp-value').val());
    if (v.type === 'number') {
      v.min = Number($('#vp-min').val()); v.max = Number($('#vp-max').val());
      v.step = Number($('#vp-step').val()); v.unit = $.trim($('#vp-unit').val());
    }
    if (v.type === 'list') v.options = $('#vp-opts').val().split('\n').map(function(s) { return $.trim(s); }).filter(function(s) { return s; });
    return v;
  }

  function varsLoad() { vLoad(varsRender); }

  function pageConfigVariables() {
    ensureStyle();
    VP.edit = null;
    A.setContent(
      '<div class="container py-4" id="vp-page">' +
        A.uiHeader('Variables', '<button type="button" class="btn btn-primary" id="vp-new">Ajouter une variable</button>') +
        '<p class="ag-muted">Valeurs gardées par la box, sans appareil derrière. Les règles s\'en servent comme déclencheur, ' +
          'condition ou action (et <code>{var:Nom}</code> dans les textes et la valeur d\'une condition) ; la page <b>Appareils › Synthèse</b>, l\'IA, Matter et MQTT ' +
          'peuvent aussi les lire et les modifier. 32 variables au plus.</p>' +
        '<div id="vp-editor" style="display:none;" class="ag-card mb-3"></div>' +
        '<div id="vp-list">' + SPINNER + '</div>' +
      '</div>');
    var page = $('#vp-page');
    function openEditor(v) {
      VP.edit = v;
      $('#vp-editor').html(varsEditorHtml(v)).show();
      $('#vp-name').focus();
    }
    page.on('click', '#vp-new', function() { openEditor({ type: 'switch' }); });
    page.on('click', '.vp-edit', function() { openEditor(JSON.parse(JSON.stringify(V.list[parseInt($(this).attr('data-i'), 10)]))); });
    page.on('change', '#vp-type', function() {
      var cur = varsEditorCollect();
      cur.value = '';
      openEditor($.extend({}, VP.edit, cur));
    });
    page.on('click', '#vp-cancel', function() { VP.edit = null; $('#vp-editor').hide().empty(); });
    page.on('click', '#vp-save', function() {
      var v = varsEditorCollect();
      if (!v.name) { A.showAlert('Le nom est obligatoire', 'danger'); return; }
      if (/[{}|"\\]/.test(v.name)) { A.showAlert('Nom : caractères { } | " \\ interdits', 'danger'); return; }
      if (v.type === 'number' && !(v.max > v.min)) { A.showAlert('Nombre : le max doit dépasser le min', 'danger'); return; }
      if (v.type === 'list' && !v.options.length) { A.showAlert('Liste : au moins un choix', 'danger'); return; }
      A.postJSON('/api/variables/save', v).done(function(r) {
        A.showAlert((r && r.message) || 'Variable enregistrée');
        VP.edit = null;
        $('#vp-editor').hide().empty();
        varsLoad();
      }).fail(function(xhr) { A.showAlert('Échec : ' + A.apiErrorMsg(xhr, 'enregistrement impossible'), 'danger'); });
    });
    page.on('click', '.vp-del', function() {
      var v = V.list[parseInt($(this).attr('data-i'), 10)];
      if (!v || !confirm('Supprimer la variable « ' + v.name + ' » ? Les règles qui l\'utilisent ne la trouveront plus.')) return;
      A.postJSON('/api/variables/delete', { name: v.name }).done(varsLoad)
        .fail(function(xhr) { A.showAlert('Erreur : ' + A.apiErrorMsg(xhr), 'danger'); });
    });
    vBindControls(page, 'vp', varsLoad);
    varsLoad();
    A.pageInterval(varsLoad, 5000);
  }

  // ==========================================================================
  // Groupes d'actions (handleConfigActionGroups + HTTP_ACTION_GROUPS_JS)
  // ==========================================================================

  var G = { groups: [], max: 8, maxActions: 10, edit: -1, cur: null, devs: null, led: false };
  var AG_LED_MODES = [['on', 'Allumer'], ['blink', 'Clignoter'], ['breathe', 'Respiration (Wanadoo)'], ['off', 'Éteindre']];

  function agLedAction() {
    return { type: 'led', mode: 'on', color: '#0096D6', brightness: 30, period: 1000, duration: 0 };
  }

  function groupsLoad() {
    // LED pilotable : LiXee-Box Pro uniquement
    $.getJSON('/api/led').done(function(l) { G.led = !!(l && l.available); });
    $.getJSON('/api/actiongroups/list').done(function(d) {
      G.groups = (d && d.groups) || [];
      G.max = (d && d.max) || 8;
      G.maxActions = (d && d.maxActions) || 10;
      groupsRender();
    }).fail(function(xhr) {
      $('#ag-list').html('<div class="alert alert-danger">' + A.apiErrorMsg(xhr, 'Chargement impossible') + '</div>');
    });
  }

  function groupsRender() {
    var h = '';
    if (!G.groups.length) h = '<p class="ag-muted">Aucun groupe pour l\'instant.</p>';
    G.groups.forEach(function(g, i) {
      h += '<div class="ag-card"><div class="ag-row">' +
        '<span class="ag-chip" style="background:' + safeColor(g.color) + '">' + agIconHtml(g.icon) + esc(g.name) + '</span>' +
        '<span class="ag-muted">' + (g.actions || []).length + ' action(s)' + (g.enabled === false ? ' &middot; masqué' : '') + '</span>' +
        (g.matter ? '<span class="badge bg-info text-dark" title="Interrupteur Matter' + (g.matterOff ? ' marche/arrêt' : ' (impulsion)') + '">Matter' +
          (g.matterEp ? ' #' + g.matterEp : '') + '</span>' : '') +
        '<span style="flex:1"></span>' +
        '<button type="button" class="btn btn-sm btn-outline-secondary ag-test" data-i="' + i + '">Tester</button> ' +
        '<button type="button" class="btn btn-sm btn-outline-primary ag-edit" data-i="' + i + '">Modifier</button> ' +
        '<button type="button" class="btn btn-sm btn-outline-danger ag-del" data-i="' + i + '">Supprimer</button>' +
        '</div></div>';
    });
    $('#ag-list').html(h);
    $('#ag-new').prop('disabled', G.groups.length >= G.max);
  }

  // Catalogue des appareils : charge a la premiere ouverture de l'editeur
  function ensureDevs(cb) {
    if (G.devs) { cb(); return; }
    $.getJSON('/api/actiongroups/devices').done(function(d) { G.devs = d || []; tLoad(cb); })
      .fail(function() { A.showAlert('Chargement des appareils impossible', 'danger'); });
  }

  function devById(i) {
    for (var k = 0; k < G.devs.length; k++) if (G.devs[k].i === i) return G.devs[k];
    return null;
  }

  function showEditor(g) {
    G.cur = g;
    var h = '<div class="ag-row mb-3">' +
      '<div><label class="ag-muted">Nom</label><div class="ag-namegrp">' +
        '<button type="button" id="ag-iconbtn" class="ag-iconbtn"></button>' +
        '<input id="ag-name" class="form-control" maxlength="47" value="' + esc(g.name) + '"></div></div>' +
      '<div><label class="ag-muted">Couleur</label><br><input id="ag-color" type="color" class="form-control form-control-color" style="width:70px" value="' + esc(safeColor(g.color)) + '"></div>' +
      '<div class="form-check form-switch mt-4"><input class="form-check-input" type="checkbox" id="ag-enabled"' + (g.enabled !== false ? ' checked' : '') +
        '><label class="form-check-label" for="ag-enabled">Bouton affiché</label></div>' +
      '</div>' +
      // Interrupteur Matter (prise On/Off virtuelle) : impulsion, ou marche/arret
      // avec un groupe d'extinction
      '<div class="ag-row mb-3">' +
        '<div class="form-check form-switch"><input class="form-check-input" type="checkbox" id="ag-matter"' + (g.matter ? ' checked' : '') +
          '><label class="form-check-label" for="ag-matter">Créer un interrupteur Matter</label></div>' +
        '<div id="ag-matter-opts"' + (g.matter ? '' : ' style="display:none"') + '><label class="ag-muted">À l\'extinction, lancer</label> ' +
          '<select id="ag-matter-off" class="form-select form-select-sm" style="display:inline-block;width:auto">' +
          '<option value="">rien (impulsion : retour automatique sur éteint)</option>' +
          G.groups.filter(function(o) { return o.name !== g.name; }).map(function(o) {
            return '<option value="' + esc(o.name) + '"' + (o.name === g.matterOff ? ' selected' : '') + '>' + esc(o.name) + '</option>';
          }).join('') +
          '</select></div>' +
      '</div>' +
      '<div class="ag-muted small mb-2">L\'interrupteur apparaît dans Home Assistant, Apple Maison... comme une prise. ' +
        'Il se retire ou se remet depuis la page Matter.</div>' +
      '<div id="ag-acts"></div>' +
      '<button type="button" class="btn btn-sm btn-secondary" id="ag-add-act">Ajouter une action</button> ' +
      '<button type="button" class="btn btn-primary" id="ag-save">Enregistrer</button> ' +
      '<button type="button" class="btn btn-outline-secondary" id="ag-cancel">Annuler</button>';
    $('#ag-editor').html(h).show();
    updateIconBtn();
    renderActs();
  }

  function updateIconBtn() {
    var b = $('#ag-iconbtn');
    var s = agSvg(G.cur.icon);
    if (s) {
      b.html(s).removeClass('empty').attr('title', AG_ICONS[G.cur.icon][1] + ' (changer)');
    } else if (G.cur.icon) {
      b.html(esc(G.cur.icon)).removeClass('empty').attr('title', 'Changer l’icône');
    } else {
      b.html('+').addClass('empty').attr('title', 'Choisir une icône');
    }
    b.attr('aria-label', b.attr('title'));
  }

  function renderActs() {
    var h = '';
    G.cur.actions.forEach(function(a, j) {
      // Actions "Appareil", "Requete HTTP" et "LED de la box" (Pro) ; les autres
      // types d'un fichier edite a la main sont conserves tels quels.
      var isLed = a.type === 'led', isWh = a.type === 'webhook', isVar = a.type === 'variable', isTh = a.type === 'thermostat';
      var typeSel = '<select class="form-select ag-type" data-j="' + j + '" style="width:190px">' +
        '<option value="device"' + (isLed || isWh || isVar || isTh ? '' : ' selected') + '>Appareil</option>' +
        '<option value="thermostat"' + (isTh ? ' selected' : '') + '>Thermostat</option>' +
        '<option value="webhook"' + (isWh ? ' selected' : '') + '>Requête HTTP (webhook)</option>' +
        '<option value="variable"' + (isVar ? ' selected' : '') + '>Variable</option>' +
        ((G.led || isLed) ? '<option value="led"' + (isLed ? ' selected' : '') + '>LED de la box</option>' : '') + '</select>';
      if (isWh) {
        h += '<div class="ag-act" data-j="' + j + '"><div class="ag-row mb-2">' + typeSel +
          '<span style="flex:1"></span><button type="button" class="btn btn-sm btn-outline-danger ag-rm" data-j="' + j + '">Retirer</button></div>' +
          whFieldsHtml(a, true) + '</div>';
        return;
      }
      if (isVar || isTh) {
        h += '<div class="ag-act" data-j="' + j + '"><div class="ag-row mb-2">' + typeSel +
          '<span style="flex:1"></span><button type="button" class="btn btn-sm btn-outline-danger ag-rm" data-j="' + j + '">Retirer</button></div>' +
          (isTh ? tActHtml(a) : vActHtml(a)) + '</div>';
        return;
      }
      if (isLed) {
        var color = /^#[0-9a-fA-F]{6}$/.test(a.color || '') ? a.color : '#0096D6';
        h += '<div class="ag-act"><div class="ag-row">' + typeSel +
          '<select class="form-select ag-led" data-j="' + j + '" data-k="mode" style="width:190px">' +
          AG_LED_MODES.map(function(m) { return '<option value="' + m[0] + '"' + (m[0] === (a.mode || 'on') ? ' selected' : '') + '>' + m[1] + '</option>'; }).join('') + '</select>';
        if (a.mode !== 'off') {
          h += '<input type="color" class="form-control form-control-color ag-led" data-j="' + j + '" data-k="color" title="Couleur" value="' + esc(color) + '">' +
            '<label class="ag-muted">Luminosité %</label><input type="number" class="form-control ag-led" data-j="' + j + '" data-k="brightness" min="1" max="100" style="width:80px" value="' + esc(a.brightness !== undefined ? a.brightness : 30) + '">';
          if (a.mode === 'blink' || a.mode === 'breathe') {
            h += '<label class="ag-muted">Période ms</label><input type="number" class="form-control ag-led" data-j="' + j + '" data-k="period" min="100" step="100" style="width:95px" value="' + esc(a.period || 1000) + '">';
          }
          h += '<label class="ag-muted">Durée s</label><input type="number" class="form-control ag-led" data-j="' + j + '" data-k="duration" min="0" style="width:85px" title="0 : reste allumée" value="' + esc(a.duration || 0) + '">';
        }
        h += '<span style="flex:1"></span><button type="button" class="btn btn-sm btn-outline-danger ag-rm" data-j="' + j + '">Retirer</button></div>' +
          (G.led ? '' : '<div class="ag-muted small mt-1">LiXee-Box Pro uniquement : action ignorée sur cette box.</div>') + '</div>';
        return;
      }
      if (a.type && a.type !== 'device') {
        h += '<div class="ag-act"><div class="ag-row"><span class="ag-muted">Action de type ' + esc(a.type) +
          ' (conservée telle quelle)</span><span style="flex:1"></span>' +
          '<button type="button" class="btn btn-sm btn-outline-danger ag-rm" data-j="' + j + '">Retirer</button></div></div>';
        return;
      }
      h += '<div class="ag-act"><div class="ag-row">' + typeSel +
        '<select class="form-select ag-dev" data-j="' + j + '" style="width:230px"><option value="">-- appareil --</option>';
      var known = false;
      G.devs.forEach(function(d) {
        if (d.i === a.IEEE) known = true;
        h += '<option value="' + esc(d.i) + '"' + (d.i === a.IEEE ? ' selected' : '') + '>' + esc(d.n) + '</option>';
      });
      if (a.IEEE && !known) h += '<option value="' + esc(a.IEEE) + '" selected>' + esc(a.IEEE) + ' (absent)</option>';
      h += '</select><select class="form-select ag-name" data-j="' + j + '" style="width:230px"><option value="">-- action --</option>';
      var dd = devById(a.IEEE), knownA = false;
      (dd ? dd.a : []).forEach(function(x) {
        if (x.n === a.actionName) knownA = true;
        h += '<option value="' + esc(x.n) + '"' + (x.n === a.actionName ? ' selected' : '') + '>' + esc(x.n) + '</option>';
      });
      if (a.actionName && !knownA) h += '<option value="' + esc(a.actionName) + '" selected>' + esc(a.actionName) + '</option>';
      h += '</select>';
      var adj = agAdj(a);
      if (adj) {
        // Valeur choisie : position, niveau ou consigne ; celle du modele par defaut
        h += '<div class="input-group" style="width:130px"><input type="number" class="form-control ag-val" style="background-image:none;padding-right:.5rem" data-j="' + j + '" min="' + adj.lo + '" max="' + adj.hi +
          '" step="' + adj.st + '" value="' + esc(agAdjVal(a, adj)) + '" title="De ' + adj.lo + ' à ' + adj.hi + ' ' + esc(adj.un) + '" aria-label="Valeur">' +
          '<span class="input-group-text">' + esc(adj.un) + '</span></div>';
      }
      h += '<button type="button" class="btn btn-sm btn-outline-danger ag-rm" data-j="' + j + '">Retirer</button></div></div>';
    });
    if (!G.cur.actions.length) h = '<p class="ag-muted">Aucune action. Cliquez sur « Ajouter une action ».</p>';
    $('#ag-acts').html(h);
  }

  // Action dont la valeur se choisit (lo, hi, st, un, df), sinon null
  function agAdj(a) {
    if (a.type && a.type !== 'device') return null;
    var d = devById(a.IEEE);
    return (d ? d.a : []).filter(function(x) { return x.n === a.actionName && x.lo !== undefined; })[0] || null;
  }
  function agAdjVal(a, adj) {
    if (a.value === '' || a.value === undefined || a.value === null) return adj.df === undefined ? '' : adj.df;
    return adj.un === '°C' && parseFloat(a.value) > 100 ? parseFloat(a.value) / 100 : a.value;
  }

  function openIconPicker() {
    if (typeof AG_ICONS === 'undefined') { A.showAlert('Catalogue d’icônes indisponible', 'danger'); return; }
    var byTheme = {};
    Object.keys(AG_ICONS).forEach(function(n) { var t = AG_ICONS[n][0]; (byTheme[t] = byTheme[t] || []).push(n); });
    var h = '<div class="agm" role="dialog" aria-modal="true" aria-label="Choisir une icône">' +
      '<div class="agm-head"><span>Choisir une icône</span><button type="button" class="btn-close agm-close" aria-label="Fermer"></button></div>' +
      '<div class="agm-body">';
    AG_THEMES.forEach(function(label, t) {
      if (!byTheme[t]) return;
      h += '<div class="agm-cat">' + esc(label) + '</div><div class="agm-grid">';
      byTheme[t].forEach(function(n) {
        var l = esc(AG_ICONS[n][1]);
        h += '<button type="button" class="agm-ic' + (n === G.cur.icon ? ' sel' : '') + '" data-n="' + esc(n) + '" title="' + l + '" aria-label="' + l + '">' + agSvg(n) + '</button>';
      });
      h += '</div>';
    });
    h += '<div class="agm-cat">Aucune</div><div class="agm-grid"><button type="button" class="agm-ic' + (G.cur.icon ? '' : ' sel') +
      '" data-n="" title="Aucune icône" aria-label="Aucune icône">∅</button></div></div></div>';
    $('#ag-icon-modal').html(h).show();
    $(document).on('keydown.agicons', function(e) { if (e.key === 'Escape') closeIconPicker(); });
    $('#ag-icon-modal .agm-ic.sel').trigger('focus');
  }

  function closeIconPicker() {
    $('#ag-icon-modal').hide().empty();
    $(document).off('keydown.agicons');
    $('#ag-iconbtn').trigger('focus');
  }

  function saveGroup() {
    var g = G.cur;
    g.name = $.trim($('#ag-name').val());
    g.color = $('#ag-color').val();
    g.enabled = $('#ag-enabled').is(':checked');
    g.matter = $('#ag-matter').is(':checked');
    g.matterOff = g.matter ? ($('#ag-matter-off').val() || '') : '';
    if (!g.name) { A.showAlert('Le nom est obligatoire', 'danger'); return; }
    if (g.actions.some(function(a) { return (!a.type || a.type === 'device') && (!a.IEEE || !a.actionName); })) {
      A.showAlert('Chaque action doit avoir un appareil et une action', 'danger');
      return;
    }
    var badVal = $('#ag-acts .ag-val').filter(function() { return this.value === '' || !this.checkValidity(); }).first();
    if (badVal.length) {
      badVal.addClass('is-invalid').trigger('focus');
      A.showAlert('Valeur invalide. ' + badVal.attr('title') + (badVal.attr('step') === '0.5' ? ', par pas de 0,5' : ''), 'danger');
      return;
    }
    if (g.actions.some(function(a) { return a.type === 'variable' && !a['var']; })) {
      A.showAlert('Variable : choisissez la variable', 'danger');
      return;
    }
    var thErr = '';
    $('#ag-acts .th-box').each(function() { thErr = tCheck($(this), false) || thErr; });
    if (thErr) { A.showAlert('Thermostat : ' + esc(thErr), 'danger'); return; }
    if (g.actions.some(function(a) { return a.type === 'webhook' && !whValid(a); })) {
      A.showAlert('Requête HTTP : URL invalide (http:// ou https:// attendu)', 'danger');
      return;
    }
    var body = JSON.parse(JSON.stringify(g));
    if (G.edit >= 0) body.index = G.edit;
    A.postJSON('/api/actiongroups/save', body).done(function() {
      $('#ag-editor').hide().empty();
      groupsLoad();
    }).fail(function(xhr) {
      var m = (xhr.responseJSON && (xhr.responseJSON.error || xhr.responseJSON.message)) || '';
      A.showAlert('Échec : ' + esc(m || 'enregistrement impossible'), 'danger');
    });
  }

  function pageConfigActionGroups() {
    ensureStyle();
    G.devs = null;
    A.setContent(
      '<div class="container py-4" id="ag-page">' +
        A.uiHeader('Groupes d\'actions', '<button type="button" class="btn btn-primary" id="ag-new">Ajouter un groupe</button>') +
        '<p class="ag-muted">Un groupe rassemble plusieurs actions, sur des appareils différents, derrière un seul bouton ' +
          'affiché en haut de la page <b>Appareils › Synthèse</b>. Une règle peut aussi déclencher un groupe.</p>' +
        '<div id="ag-list">' + SPINNER + '</div>' +
        '<div id="ag-editor" style="display:none;" class="ag-card mt-3"></div>' +
        '<div id="ag-icon-modal" class="agm-back" style="display:none"></div>' +
      '</div>');
    var page = $('#ag-page');

    page.on('click', '#ag-new', function() {
      G.edit = -1;
      ensureDevs(function() { showEditor({ name: '', icon: '', color: '#0d6efd', enabled: true, actions: [] }); });
    });
    page.on('click', '.ag-edit', function() {
      var i = parseInt($(this).attr('data-i'), 10);
      G.edit = i;
      ensureDevs(function() { showEditor(JSON.parse(JSON.stringify(G.groups[i]))); });
    });
    page.on('click', '.ag-del', function() {
      if (!confirm('Supprimer ce groupe ?')) return;
      A.postJSON('/api/actiongroups/delete', { index: parseInt($(this).attr('data-i'), 10) })
        .done(groupsLoad).fail(function(xhr) { A.showAlert('Erreur : ' + A.apiErrorMsg(xhr), 'danger'); });
    });
    page.on('click', '.ag-test', function() {
      A.postJSON('/api/actiongroups/run', { index: parseInt($(this).attr('data-i'), 10) }).done(function(d) {
        A.showAlert((d && d.sent !== undefined ? d.sent : 0) + ' action(s) envoyée(s)');
      }).fail(function(xhr) { A.showAlert('Échec : ' + A.apiErrorMsg(xhr), 'danger'); });
    });

    page.on('click', '#ag-iconbtn', openIconPicker);
    page.on('change', '#ag-matter', function() { $('#ag-matter-opts').toggle(this.checked); });
    page.on('click', '#ag-icon-modal', function(e) { if (e.target === this) closeIconPicker(); });
    page.on('click', '.agm-close', closeIconPicker);
    page.on('click', '.agm-ic', function() {
      G.cur.icon = $(this).attr('data-n') || '';
      updateIconBtn();
      closeIconPicker();
    });
    page.on('click', '#ag-add-act', function() {
      if (G.cur.actions.length >= G.maxActions) { A.showAlert(G.maxActions + ' actions maximum par groupe', 'danger'); return; }
      G.cur.actions.push({ type: 'device', IEEE: '', actionName: '', endpoint: 1, command: -1, value: '' });
      renderActs();
    });
    page.on('change', '.ag-type', function() {
      var j = parseInt($(this).attr('data-j'), 10);
      var t = $(this).val();
      G.cur.actions[j] = t === 'led' ? agLedAction()
        : t === 'webhook' ? { type: 'webhook' }
        : t === 'variable' ? { type: 'variable', 'var': '', op: 'set', value: '' }
        : t === 'thermostat' ? { type: 'thermostat', op: 'set', value: '' }
        : { type: 'device', IEEE: '', actionName: '', endpoint: 1, command: -1, value: '' };
      renderActs();
      // Nouveau webhook : champs du modele par defaut repris dans le groupe
      if (t === 'webhook') {
        var box = $('#ag-acts .ag-act[data-j="' + j + '"] .wh-box');
        G.cur.actions[j] = whCollect(box);
      }
      // Thermostat unique : deja choisi
      if (t === 'thermostat') G.cur.actions[j] = tActCollect($('#ag-acts .ag-act[data-j="' + j + '"] .th-box'));
    });
    whBind(page, function(box) {
      var j = parseInt(box.closest('.ag-act').attr('data-j'), 10);
      if (!isNaN(j) && G.cur && G.cur.actions[j]) G.cur.actions[j] = whCollect(box);
    });
    vBind(page, function(box) {
      var j = parseInt(box.closest('.ag-act').attr('data-j'), 10);
      if (!isNaN(j) && G.cur && G.cur.actions[j]) G.cur.actions[j] = vActCollect(box);
    });
    tBind(page, function(box) {
      var j = parseInt(box.closest('.ag-act').attr('data-j'), 10);
      if (!isNaN(j) && G.cur && G.cur.actions[j]) G.cur.actions[j] = tActCollect(box);
    });
    vLoad();
    page.on('change', '.ag-led', function() {
      var a = G.cur.actions[parseInt($(this).attr('data-j'), 10)];
      var k = $(this).attr('data-k'), v = $(this).val();
      if (k === 'mode') {
        // Periode par defaut du mode choisi : 1 s pour clignoter, 4 s pour respirer
        if (v === 'breathe' && (a.period || 0) <= 1000) a.period = 4000;
        else if (v === 'blink' && a.period === 4000) a.period = 1000;
        a.mode = v; renderActs(); return;
      }
      if (k === 'color') { a.color = String(v).toUpperCase(); return; }
      var n = parseInt(v, 10);
      if (k === 'brightness') a.brightness = Math.min(100, Math.max(1, n || 30));
      else if (k === 'period') a.period = Math.max(100, n || 1000);
      else a.duration = Math.max(0, n || 0);
    });
    page.on('click', '.ag-rm', function() {
      G.cur.actions.splice(parseInt($(this).attr('data-j'), 10), 1);
      renderActs();
    });
    page.on('change', '.ag-dev', function() {
      var a = G.cur.actions[parseInt($(this).attr('data-j'), 10)];
      a.IEEE = $(this).val();
      a.actionName = '';
      a.value = '';
      var d = devById(a.IEEE);
      if (d && d.a.length) a.endpoint = d.a[0].e;
      renderActs();
    });
    page.on('change', '.ag-name', function() {
      var a = G.cur.actions[parseInt($(this).attr('data-j'), 10)];
      a.actionName = $(this).val();
      var d = devById(a.IEEE);
      if (d) d.a.forEach(function(x) { if (x.n === a.actionName) a.endpoint = x.e; });
      var adj = agAdj(a);
      a.value = adj && adj.df !== undefined ? String(adj.df) : '';
      renderActs();
    });
    page.on('input change', '.ag-val', function() {
      G.cur.actions[parseInt($(this).attr('data-j'), 10)].value = $(this).val();
      $(this).toggleClass('is-invalid', this.value === '' || !this.checkValidity());
    });
    page.on('click', '#ag-save', saveGroup);
    page.on('click', '#ag-cancel', function() { $('#ag-editor').hide().empty(); });

    loadIcons().then(groupsLoad);
  }

  // ==========================================================================
  // Barre de boutons des groupes (page Appareils)
  // ==========================================================================

  function runFromBar(btn) {
    if (btn.disabled) return;
    var idx = parseInt(btn.getAttribute('data-idx'), 10);
    var lbl = btn.querySelector('.ag-lbl');
    var old = lbl.textContent;
    function done(ok, txt) {
      btn.classList.add(ok ? 'ok' : 'ko');
      lbl.textContent = txt;
      setTimeout(function() { btn.classList.remove('ok', 'ko'); lbl.textContent = old; btn.disabled = false; }, 1800);
    }
    btn.disabled = true;
    lbl.textContent = '...';
    A.postJSON('/api/actiongroups/run', { index: idx })
      .done(function(d) { done(true, '✓ ' + ((d && d.sent) || 0)); })
      .fail(function() { done(false, '✗'); });
  }

  /**
   * Affiche les boutons des groupes actives dans target (selecteur ou element).
   * Rien n'est affiche s'il n'existe aucun groupe. Renvoie une promesse.
   */
  function renderBar(target) {
    ensureStyle();
    var el = $(target);
    if (!el.length) return $.Deferred().resolve().promise();
    return loadIcons().then(function() {
      return $.ajax({ url: '/api/actiongroups/list', dataType: 'json', global: false });
    }).then(function(d) {
      var groups = ((d && d.groups) || []).filter(function(g) { return g.enabled !== false; });
      if (!groups.length) { el.empty(); return; }
      var h = '<div class="d-flex flex-wrap align-items-center gap-2 mb-4">';
      groups.forEach(function(g) {
        h += '<button type="button" class="ag-btn" data-idx="' + (parseInt(g.index, 10) || 0) + '" style="background:' + safeColor(g.color) + ';">' +
          agIconHtml(g.icon) + '<span class="ag-lbl">' + esc(g.name) + '</span></button>';
      });
      el.html(h + '</div>');
      el.off('click.agbar').on('click.agbar', '.ag-btn', function() { runFromBar(this); });
    }, function() { el.empty(); });
  }

  window.LixeeActionGroups = { renderBar: renderBar };

  A.registerPage('configRules', pageConfigRules);
  A.registerPage('addRule', function() { openEditor('add'); });
  A.registerPage('editRule', function() { openEditor('edit'); });
  A.registerPage('configActionGroups', pageConfigActionGroups);
  A.registerPage('configVariables', pageConfigVariables);
})();
