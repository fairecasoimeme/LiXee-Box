// ============================================================================
// Page Assistants IA (#configMcp) - serveur MCP de la box (lecture ; commandes
// pour les jetons crees avec "Autoriser les commandes")
// API : /api/mcp (voir components/webserver/web_mcp.cpp).
//
//  - interrupteurs : serveur MCP actif, acces via le tunnel ;
//  - adresses a copier (locale, tunnel) ;
//  - jetons : liste, revocation, creation. Un jeton cree n'est affiche
//    qu'une fois (la box n'en garde que l'empreinte), avec la commande
//    Claude Code et le bloc de configuration Claude Desktop prets a copier.
// ============================================================================
(function() {
  'use strict';
  var A = window.LixeeApp;
  if (!A) return;
  var esc = A.escHtml;

  var last = null;        // dernier etat recu
  var gen = 0;            // incremente a chaque affichage de la page

  var TOOLS = 'appareils et leurs valeurs &middot; &eacute;lectricit&eacute; en ce moment &middot; ' +
    'historique d\'&eacute;nergie &middot; historique des prises &middot; compteur Linky &middot; tarifs &middot; ' +
    'conseils et abonnement &middot; d&eacute;lestage &middot; routeur solaire &middot; bornes de recharge &middot; chauffage &middot; r&egrave;gles &middot; groupes d\'actions &middot; ' +
    'notifications &middot; &eacute;tat de la box';
  var CONTROLS = 'allumer, &eacute;teindre, ouvrir, fermer ou positionner un appareil (prises, lumi&egrave;res, volets) ' +
    '&middot; lancer un groupe d\'actions &middot; r&eacute;gler le chauffage (consigne, mode, hors-gel) ' +
    '&middot; r&eacute;gler le d&eacute;lestage (paliers, d&eacute;clenchement) ou tout rallumer &middot; r&eacute;gler le routeur solaire ' +
    '&middot; d&eacute;marrer, arr&ecirc;ter ou limiter une borne de recharge';
  var ADVANCED = 'lire et &eacute;crire des attributs Zigbee (r&eacute;glages des appareils, sens d\'un moteur de volet...) ' +
    '&middot; cr&eacute;er, modifier, activer ou supprimer des r&egrave;gles et des groupes d\'actions';

  function onPage() {
    return (window.location.hash.replace('#', '').split('?')[0]) === 'configMcp';
  }

  function pad2(n) { return (n < 10 ? '0' : '') + n; }

  function fmtDate(t) {
    if (!t) return '&ndash;';
    var d = new Date(t * 1000);
    return pad2(d.getDate()) + '/' + pad2(d.getMonth() + 1) + '/' + d.getFullYear() + ' ' +
           pad2(d.getHours()) + ':' + pad2(d.getMinutes());
  }

  function fmtAgo(t) {
    if (!t) return 'jamais';
    var s = Math.max(0, Math.round(Date.now() / 1000 - t));
    if (s < 60) return '&agrave; l\'instant';
    if (s < 3600) return 'il y a ' + Math.floor(s / 60) + ' min';
    if (s < 86400) return 'il y a ' + Math.floor(s / 3600) + ' h';
    if (s < 30 * 86400) return 'il y a ' + Math.floor(s / 86400) + ' j';
    return fmtDate(t);
  }

  // Copie dans le presse-papiers ; en HTTP (adresse locale), navigator.clipboard
  // n'existe pas : zone de texte temporaire et execCommand
  function copyText(text) {
    function done() { A.showAlert('Copi&eacute; dans le presse-papiers'); }
    if (navigator.clipboard && window.isSecureContext) {
      navigator.clipboard.writeText(text).then(done, function() { A.showAlert('Copie impossible', 'danger'); });
      return;
    }
    var ta = document.createElement('textarea');
    ta.value = text;
    ta.setAttribute('readonly', '');
    ta.style.position = 'absolute';
    ta.style.left = '-9999px';
    document.body.appendChild(ta);
    ta.select();
    var ok = false;
    try { ok = document.execCommand('copy'); } catch (e) {}
    document.body.removeChild(ta);
    if (ok) done(); else A.showAlert('Copie impossible : s&eacute;lectionner le texte', 'danger');
  }

  function copyRow(id, text, muted) {
    return '<div class="input-group input-group-sm mb-2">' +
             '<input type="text" class="form-control font-monospace' + (muted ? ' text-muted' : '') + '" id="' + id +
               '" readonly value="' + esc(text) + '">' +
             '<button class="btn btn-outline-secondary mcp-copy" type="button" data-src="' + id + '" title="Copier">' +
               '<svg xmlns="http://www.w3.org/2000/svg" width="14" height="14" fill="currentColor" viewBox="0 0 16 16">' +
               '<path d="M4 2a2 2 0 0 1 2-2h8a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2zm2-1a1 1 0 0 0-1 1v8a1 1 0 0 0 1 1h8a1 1 0 0 0 1-1V2a1 1 0 0 0-1-1zM2 5a1 1 0 0 0-1 1v8a1 1 0 0 0 1 1h8a1 1 0 0 0 1-1v-1h1v1a2 2 0 0 1-2 2H2a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2h1v1z"/>' +
               '</svg></button>' +
           '</div>';
  }

  function pageConfigMcp() {
    ++gen;
    last = null;

    A.setContent(
      '<div class="container py-4">' +
        '<h4 class="mb-4">Assistants IA (MCP)' + '<a href="javascript:void(0)" onclick="showPopup(\'popupHelpMcp\')" class="ms-2 text-muted text-decoration-none" title="Aide"><span class="hi">?</span></a>' + '</h4>' +

        '<div class="card shadow-sm mb-3"><div class="card-body">' +
          '<h6 class="card-title text-uppercase text-muted small fw-semibold">Serveur MCP <span id="mcp-badge" class="badge bg-secondary ms-1">&hellip;</span></h6>' +
          '<p class="text-muted small">Les assistants IA compatibles MCP (Claude, ChatGPT, Vibe de Mistral&hellip;) ' +
            'et les logiciels qui en utilisent (Claude Code, Cursor, VS Code&hellip;) lisent la box : appareils, ' +
            '&eacute;nergie, chauffage, r&egrave;gles&hellip; Les commandes ne sont possibles qu\'avec un acc&egrave;s ' +
            'qui les autorise.</p>' +
          '<div class="form-check form-switch mb-1">' +
            '<input class="form-check-input" type="checkbox" id="mcp-enable" disabled>' +
            '<label class="form-check-label" for="mcp-enable">Activer le serveur MCP</label>' +
          '</div>' +
          '<div id="mcp-pass-warning" class="alert alert-warning py-2 small" style="display:none;">' +
            'Le serveur MCP demande un mot de passe sur la box, en local comme via le tunnel. ' +
            '<a href="#configHTTP" class="alert-link">D&eacute;finir le mot de passe (Syst&egrave;me &rsaquo; S&eacute;curit&eacute;)</a></div>' +
          '<div class="form-check form-switch">' +
            '<input class="form-check-input" type="checkbox" id="mcp-tunnel" disabled>' +
            '<label class="form-check-label" for="mcp-tunnel">Autoriser via le tunnel</label>' +
          '</div>' +
          '<div class="form-text mb-2">Acc&egrave;s depuis Internet par l\'adresse du tunnel. ' +
            'Demande que le tunnel et sa protection HTTP soient actifs.</div>' +
          '<div id="mcp-tunnel-warning" class="alert alert-warning py-2 small" style="display:none;">' +
            'Le tunnel n\'est pas pr&ecirc;t (d&eacute;sactiv&eacute; ou sans protection HTTP) : l\'acc&egrave;s distant ' +
            'reste refus&eacute;. <a href="#configTunnel" class="alert-link">Configurer le tunnel</a></div>' +
          '<div id="mcp-urls" class="mt-3"></div>' +
        '</div></div>' +

        '<div class="card shadow-sm mb-3"><div class="card-body">' +
          '<h6 class="card-title text-uppercase text-muted small fw-semibold">Assistant en ligne (web, mobile, vocal)' + '<a href="javascript:void(0)" onclick="showPopup(\'popupHelpMcpOnline\')" class="ms-2 text-muted text-decoration-none" title="Aide"><span class="hi">?</span></a>' + '</h6>' +
          '<p class="small text-muted mb-2">Claude, ChatGPT, Vibe (Mistral) et les autres assistants qui acceptent un ' +
            'connecteur MCP personnalis&eacute; passent par le tunnel. La connexion se fait avec l\'identifiant et le ' +
            'mot de passe de la box, sans jeton &agrave; copier.</p>' +
          '<ol class="small mb-2">' +
            '<li>Activer le <a href="#configTunnel">tunnel</a> (avec la protection HTTP) et cocher ' +
              '&laquo; Autoriser via le tunnel &raquo; ci-dessus.</li>' +
            '<li>Dans l\'assistant, ajouter un connecteur MCP personnalis&eacute; avec l\'adresse ci-dessous ' +
              '(o&ugrave; le trouver dans Claude, ChatGPT ou Vibe : voir l\'aide ' + '<a href="javascript:void(0)" onclick="showPopup(\'popupHelpMcpOnline\')" class="ms-2 text-muted text-decoration-none" title="Aide"><span class="hi">?</span></a>' + ').</li>' +
            '<li>Cliquer sur Se connecter : la box demande ses identifiants et les droits (lecture, commandes).</li>' +
            '<li>Le connecteur est alors disponible partout o&ugrave; l\'assistant l\'est (web, appli mobile, ' +
              'appli de bureau) ; ' +
              'il appara&icirc;t dans la liste des acc&egrave;s ci-dessous.</li>' +
          '</ol>' +
          '<div id="mcp-connector-url"></div>' +
        '</div></div>' +

        '<div class="card shadow-sm mb-3"><div class="card-body">' +
          '<h6 class="card-title text-uppercase text-muted small fw-semibold">Acc&egrave;s <small class="text-muted fw-normal" id="mcp-count"></small>' + '<a href="javascript:void(0)" onclick="showPopup(\'popupHelpMcpToken\')" class="ms-2 text-muted text-decoration-none" title="Aide"><span class="hi">?</span></a>' + '</h6>' +
          '<p class="small text-muted mb-2">Les assistants en ligne apparaissent ici une fois connect&eacute;s. ' +
            'Pour un logiciel install&eacute; sur un ordinateur (Claude Code, Claude Desktop, Cursor, VS Code&hellip;), ' +
            'cr&eacute;er un jeton.</p>' +
          '<div class="table-responsive"><table class="table table-sm align-middle mb-3">' +
            '<thead><tr><th>Nom</th><th>Droits</th><th>Accord&eacute;</th><th>Dernier usage</th><th></th></tr></thead>' +
            '<tbody id="mcp-tokens"><tr><td colspan="5" class="text-muted">Chargement&hellip;</td></tr></tbody>' +
          '</table></div>' +
          '<form id="mcp-new-form" autocomplete="off">' +
            '<div class="d-flex gap-2">' +
              '<input class="form-control" type="text" id="mcp-new-name" maxlength="32" placeholder="Nom : PC du bureau, Cursor&hellip;">' +
              '<button type="submit" class="btn btn-warning text-nowrap" id="mcp-new-btn">Cr&eacute;er un jeton</button>' +
            '</div>' +
            '<div class="form-check mt-2">' +
              '<input class="form-check-input" type="checkbox" id="mcp-new-control">' +
              '<label class="form-check-label" for="mcp-new-control">Autoriser les commandes ' +
                '<span class="text-muted small">(allumer, &eacute;teindre, volets, groupes d\'actions, chauffage, d&eacute;lestage, routeur, bornes)</span></label>' +
            '</div>' +
            '<div class="form-check">' +
              '<input class="form-check-input" type="checkbox" id="mcp-new-admin">' +
              '<label class="form-check-label" for="mcp-new-admin">Autoriser l\'avanc&eacute; ' +
                '<span class="text-muted small">(cr&eacute;er, modifier et supprimer des r&egrave;gles et des groupes d\'actions, requ&ecirc;tes Zigbee)</span></label>' +
            '</div>' +
          '</form>' +
          '<div class="form-text">Un jeton par assistant ou par appareil : chacun se r&eacute;voque s&eacute;par&eacute;ment. ' +
            'Les droits d\'un jeton ne changent pas : pour en donner d\'autres, cr&eacute;er un nouveau jeton.</div>' +
        '</div></div>' +

        '<div id="mcp-new-token"></div>' +

        '<div class="card shadow-sm mb-3"><div class="card-body">' +
          '<div class="d-flex justify-content-between align-items-center">' +
            '<h6 class="card-title text-uppercase text-muted small fw-semibold mb-0">Journal des connexions' + '<a href="javascript:void(0)" onclick="showPopup(\'popupHelpMcpJournal\')" class="ms-2 text-muted text-decoration-none" title="Aide"><span class="hi">?</span></a>' + '</h6>' +
            '<button type="button" class="btn btn-sm btn-outline-secondary" id="mcp-journal-refresh">Actualiser</button>' +
          '</div>' +
          '<p class="small text-muted mt-1 mb-2">Derni&egrave;res requ&ecirc;tes des assistants (MCP et OAuth), ' +
            'pour voir o&ugrave; s\'arr&ecirc;te un assistant qui n\'arrive pas &agrave; se connecter. ' +
            'Vid&eacute; au red&eacute;marrage.</p>' +
          '<div class="table-responsive"><table class="table table-sm small align-middle mb-0">' +
            '<thead><tr><th>Heure</th><th>Voie</th><th>Requ&ecirc;te</th><th>D&eacute;tail</th><th>R&eacute;sultat</th></tr></thead>' +
            '<tbody id="mcp-journal"><tr><td colspan="5" class="text-muted">&hellip;</td></tr></tbody>' +
          '</table></div>' +
        '</div></div>' +

        '<div class="card shadow-sm"><div class="card-body">' +
          '<h6 class="card-title text-uppercase text-muted small fw-semibold">Ce que l\'assistant peut faire</h6>' +
          '<p class="small mb-1"><b>Lire</b> (tous les jetons)</p>' +
          '<p class="small text-muted">' + TOOLS + '.</p>' +
          '<p class="small mb-1"><b>Commander</b> (jetons autoris&eacute;s)</p>' +
          '<p class="small text-muted">' + CONTROLS + '.</p>' +
          '<p class="small mb-1"><b>Avanc&eacute;</b> (acc&egrave;s autoris&eacute;s)</p>' +
          '<p class="small text-muted mb-0">' + ADVANCED + '. Jamais : mise &agrave; jour, r&eacute;seau, appairage, ' +
            'suppression d\'appareils, sauvegarde. Chaque commande est inscrite au journal de la box.</p>' +
        '</div></div>' +
      '</div>'
    );

    $('#mcp-enable').on('change', function() { saveConfig({ enabled: this.checked }); });
    $('#mcp-new-admin').on('change', function() { if (this.checked) $('#mcp-new-control').prop('checked', true); });
    $('#mcp-journal-refresh').on('click', refresh);
    $('#mcp-tunnel').on('change', function() { saveConfig({ tunnel: this.checked }); });
    $('#mcp-new-form').on('submit', onCreate);
    $('#page-content').off('click.mcp')
      .on('click.mcp', '.mcp-copy', function() {
        var v = $('#' + $(this).data('src')).val();
        if (v) copyText(v);
      })
      .on('click.mcp', '.mcp-revoke', function() { onRevoke($(this).data('id'), $(this).data('name')); });

    refresh();
    A.pageInterval(refresh, 30000);     // "dernier usage"
  }

  // --------------------------------------------------------------------------
  // Etat
  // --------------------------------------------------------------------------

  function refresh() {
    var myGen = gen;
    $.getJSON('/api/mcp').done(function(d) {
      if (myGen !== gen || !onPage()) return;
      render(d);
    }).fail(function(xhr) {
      if (myGen !== gen || !onPage()) return;
      $('#mcp-badge').attr('class', 'badge bg-danger ms-1').text('Erreur');
      $('#mcp-tokens').html('<tr><td colspan="5" class="text-danger">' + esc(A.apiErrorText(xhr)) + '</td></tr>');
    });
  }

  function render(d) {
    last = d;
    // Sans mot de passe sur la box, le serveur refuse tout appel (v3.6) :
    // l'interrupteur ne sert plus qu'a le desactiver
    var noPass = d.passwordSet === false;
    var live = d.enabled && !noPass;
    $('#mcp-badge').attr('class', 'badge ms-1 ' + (live ? 'bg-success' : (d.enabled ? 'bg-warning text-dark' : 'bg-secondary')))
      .text(live ? 'Actif' : (d.enabled ? 'Bloqué' : 'Désactivé'));
    $('#mcp-enable').prop('checked', !!d.enabled).prop('disabled', noPass && !d.enabled);
    $('#mcp-pass-warning').toggle(noPass);
    $('#mcp-tunnel').prop('checked', !!d.tunnel).prop('disabled', false);
    $('#mcp-tunnel-warning').toggle(!!d.tunnel && !d.tunnelReady);

    var u = '';
    if (d.url) u += '<label class="form-label small text-muted mb-1">Adresse locale</label>' + copyRow('mcp-url-local', d.url);
    if (d.tunnelUrl) {
      var on = d.tunnel && d.tunnelReady;
      u += '<label class="form-label small text-muted mb-1">Via le tunnel' + (on ? '' : ' (non autoris&eacute;)') + '</label>' +
           copyRow('mcp-url-tunnel', d.tunnelUrl, !on);
    }
    $('#mcp-urls').html(u);
    $('#mcp-connector-url').html(d.tunnelUrl
      ? copyRow('mcp-url-connector', d.tunnelUrl, !(d.tunnel && d.tunnelReady))
      : '<p class="small text-muted mb-0">L\'adresse s\'affiche ici quand le tunnel est connect&eacute;.</p>');

    var toks = $.isArray(d.tokens) ? d.tokens : [];
    $('#mcp-count').text(toks.length + ' / ' + (d.max || 8));
    if (!toks.length) {
      $('#mcp-tokens').html('<tr><td colspan="5" class="text-muted">Aucun acc&egrave;s : connectez un assistant en ligne ou cr&eacute;ez un jeton.</td></tr>');
    } else {
      $('#mcp-tokens').html(toks.map(function(t) {
        return '<tr><td>' + esc(t.name) +
               (t.kind === 'oauth' ? ' <span class="badge bg-info text-dark" title="Assistant en ligne connect&eacute; par OAuth (Claude, ChatGPT, Vibe...)">OAuth</span>' : '') +
               '</td>' +
               '<td>' + rightsLabel(t.control, t.admin) + '</td>' +
               '<td class="text-nowrap">' + fmtDate(t.created) + '</td>' +
               '<td class="text-nowrap">' + fmtAgo(t.lastUsed) + '</td>' +
               '<td class="text-end"><button type="button" class="btn btn-sm btn-outline-danger mcp-revoke" data-id="' +
                 Number(t.id) + '" data-name="' + esc(t.name) + '">R&eacute;voquer</button></td></tr>';
      }).join(''));
    }
    renderJournal(d.journal);
    var full = toks.length >= (d.max || 8);
    $('#mcp-new-btn').prop('disabled', full);
    $('#mcp-new-name').prop('disabled', full).attr('placeholder', full ? 'Nombre maximal atteint : révoquer un jeton' : 'Nom : PC du bureau, Cursor…');
  }

  // Etape lisible d'une requete du journal
  function journalStep(j) {
    var p = j.path || '';
    if (p.indexOf('/.well-known/oauth-protected-resource') === 0) return 'D&eacute;couverte (ressource)';
    if (p.indexOf('/.well-known/') === 0) return 'D&eacute;couverte (serveur OAuth)';
    if (p === '/oauth/register') return 'Enregistrement du client';
    if (p === '/oauth/authorize') return j.method === 'POST' ? 'R&eacute;ponse &agrave; l\'autorisation' : 'Page d\'autorisation';
    if (p === '/oauth/token') return 'Jeton';
    if (p === '/mcp') return j.method === 'GET' ? 'MCP (flux)' : 'MCP';
    return esc(j.method + ' ' + p);
  }

  function renderJournal(list) {
    list = $.isArray(list) ? list : [];
    if (!list.length) {
      $('#mcp-journal').html('<tr><td colspan="5" class="text-muted">Aucune requ&ecirc;te depuis le d&eacute;marrage.</td></tr>');
      return;
    }
    $('#mcp-journal').html(list.map(function(j) {
      var st = Number(j.status) || 0;
      var cls = st >= 200 && st < 400 ? 'bg-success' : (st === 401 ? 'bg-warning text-dark' : (st ? 'bg-danger' : 'bg-secondary'));
      var time = j.t ? fmtDate(j.t).slice(-5) : '?';
      return '<tr><td class="text-nowrap">' + time + '</td>' +
             '<td>' + (j.tunnel ? 'tunnel' : 'local') + '</td>' +
             '<td class="text-nowrap">' + journalStep(j) + '</td>' +
             '<td>' + esc(j.detail || '') + '</td>' +
             '<td><span class="badge ' + cls + '">' + (st || '?') + '</span></td></tr>';
    }).join(''));
  }

  function saveConfig(payload) {
    $('#mcp-enable, #mcp-tunnel').prop('disabled', true);
    A.postJSON('/api/mcp/config', payload)
      .done(function(d) { A.refreshModules(); if (onPage()) render(d); })
      .fail(function(xhr) {
        A.showAlert(esc(A.apiErrorText(xhr)), 'danger');
        refresh();
      });
  }

  // --------------------------------------------------------------------------
  // Jetons
  // --------------------------------------------------------------------------

  // Adresse a donner aux assistants : locale si connue, sinon celle du tunnel
  function clientUrl() {
    if (last && last.url) return last.url;
    if (last && last.tunnelUrl) return last.tunnelUrl;
    return window.location.origin + '/mcp';
  }

  function rightsLabel(control, admin) {
    if (admin) return '<span class="badge bg-danger">Lecture, commande et avanc&eacute;</span>';
    if (control) return '<span class="badge bg-warning text-dark">Lecture et commande</span>';
    return 'Lecture';
  }

  function showNewToken(name, token, control, admin) {
    var url = clientUrl();
    var http = url.indexOf('http://') === 0;
    var cli = 'claude mcp add --transport http lixee ' + url + ' --header "Authorization: Bearer ' + token + '"';
    var args = ['-y', 'mcp-remote', url];
    if (http) args.push('--allow-http');
    args.push('--header', 'Authorization:${AUTH_HEADER}');
    var desk = JSON.stringify({ mcpServers: { lixee: { command: 'npx', args: args,
                                                         env: { AUTH_HEADER: 'Bearer ' + token } } } }, null, 2);
    $('#mcp-new-token').html(
      '<div class="card shadow-sm mb-3 border-warning"><div class="card-body">' +
        '<div class="d-flex justify-content-between align-items-start">' +
          '<h6 class="card-title text-uppercase text-muted small fw-semibold">Nouveau jeton : ' + esc(name) +
            ' <span class="ms-1">' + rightsLabel(control, admin) + '</span></h6>' +
          '<button type="button" class="btn-close" id="mcp-new-close" aria-label="Fermer"></button>' +
        '</div>' +
        '<p class="small text-warning-emphasis mb-2">Copiez-le maintenant : la box ne le montrera plus, elle n\'en garde ' +
          'qu\'une empreinte.</p>' +
        copyRow('mcp-tok-value', token) +
        '<p class="small text-muted mt-2 mb-1">Dans tout logiciel compatible MCP (transport HTTP) : l\'adresse du ' +
          'serveur, et l\'en-t&ecirc;te <code>Authorization: Bearer</code> suivi du jeton.</p>' +
        copyRow('mcp-tok-url', url) +
        '<details class="mt-2"><summary class="small" style="cursor:pointer">Claude Code (ligne de commande)</summary>' +
          '<div class="mt-2">' + copyRow('mcp-tok-cli', cli) + '</div>' +
        '</details>' +
        '<details class="mt-2"><summary class="small" style="cursor:pointer">Claude Desktop, Cursor et autres ' +
          '(bloc <code>mcpServers</code>)</summary>' +
          '<p class="small text-muted mt-2 mb-1">&Agrave; ajouter au fichier de configuration MCP du logiciel ' +
            '(Claude Desktop : Param&egrave;tres &gt; D&eacute;veloppeur &gt; Modifier la configuration ; Node.js requis), ' +
            'puis relancer le logiciel.</p>' +
          '<div class="position-relative">' +
            '<textarea class="form-control font-monospace small" id="mcp-tok-desk" rows="12" readonly>' + esc(desk) + '</textarea>' +
            '<button class="btn btn-sm btn-outline-secondary mcp-copy position-absolute top-0 end-0 m-1" type="button" ' +
              'data-src="mcp-tok-desk">Copier</button>' +
          '</div>' +
        '</details>' +
      '</div></div>'
    );
    $('#mcp-new-close').on('click', function() { $('#mcp-new-token').empty(); });
  }

  function onCreate(e) {
    e.preventDefault();
    var name = $.trim($('#mcp-new-name').val());
    if (!name) {
      A.showAlert('Donnez un nom au jeton (assistant ou appareil qui l\'utilisera)', 'danger');
      $('#mcp-new-name').focus();
      return;
    }
    var admin = $('#mcp-new-admin').is(':checked');
    var control = admin || $('#mcp-new-control').is(':checked');
    $('#mcp-new-btn').prop('disabled', true);
    A.postJSON('/api/mcp/token', { name: name, control: control, admin: admin })
      .done(function(r) {
        if (!onPage()) return;
        $('#mcp-new-name').val('');
        $('#mcp-new-control, #mcp-new-admin').prop('checked', false);
        showNewToken(name, r.token, control, admin);
        refresh();
      })
      .fail(function(xhr) {
        A.showAlert(esc(A.apiErrorText(xhr)), 'danger');
        $('#mcp-new-btn').prop('disabled', false);
      });
  }

  function onRevoke(id, name) {
    if (!window.confirm('Révoquer l\'accès « ' + name + ' » ? L\'assistant qui l\'utilise ne pourra ' +
                        'plus rien lire ni commander.')) return;
    A.postJSON('/api/mcp/revoke', { id: Number(id) })
      .done(function() { A.showAlert('Accès révoqué'); refresh(); })
      .fail(function(xhr) { A.showAlert(esc(A.apiErrorText(xhr)), 'danger'); refresh(); });
  }

  A.registerPage('configMcp', pageConfigMcp);
})();
