/* KESTREL dashboard — zero-dependency vanilla JS */
'use strict';

const $ = (sel, root = document) => root.querySelector(sel);
const $$ = (sel, root = document) => Array.from(root.querySelectorAll(sel));

const nf0 = new Intl.NumberFormat('en-US', { maximumFractionDigits: 0 });
const nf2 = new Intl.NumberFormat('en-US', { minimumFractionDigits: 2, maximumFractionDigits: 2 });

const TABS = ['overview', 'crypto', 'options', 'agents', 'trades', 'intelligence', 'tune', 'lottery', 'system'];
function hashTab() {
  const h = (location.hash || '').replace(/^#/, '');
  return TABS.includes(h) ? h : 'overview';
}

const state = {
  data: null,
  health: null,
  activeTab: hashTab(),
  tradeFilter: 'all',
  drawerOpen: false,
  priceHistory: { BTC: [], ETH: [], SOL: [], SPY: [], QQQ: [] },
  fetchFailures: 0,
  lastSuccess: 0,
};

/* ------------------------------------------------------------------ */
/* formatting                                                          */
/* ------------------------------------------------------------------ */

function esc(v) {
  return String(v ?? '').replace(/[&<>"']/g, ch => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[ch]));
}
function isNum(v) { return typeof v === 'number' && isFinite(v); }
function fmtUsd(v) {
  if (!isNum(v)) return '—';
  return (v < 0 ? '-$' : '$') + nf2.format(Math.abs(v));
}
function fmtUsdSigned(v) {
  if (!isNum(v)) return '—';
  return (v >= 0 ? '+$' : '-$') + nf2.format(Math.abs(v));
}
function fmtPct(v, d = 2, signed = false) {
  if (!isNum(v)) return '—';
  return (signed && v > 0 ? '+' : '') + v.toFixed(d) + '%';
}
function fmtPrice(v) {
  if (!isNum(v)) return '—';
  const a = Math.abs(v);
  if (a >= 1000) return nf2.format(v);
  if (a >= 100) return v.toFixed(2);
  if (a >= 1) return v.toFixed(4);
  if (a >= 0.01) return v.toFixed(4);
  return v.toFixed(5);
}
function fmtQty(v) {
  if (!isNum(v)) return '—';
  const a = Math.abs(v);
  if (a >= 1000) return nf2.format(v);
  if (a >= 100) return v.toFixed(2);
  if (a >= 1) return parseFloat(v.toFixed(4)).toString();
  if (a >= 0.01) return parseFloat(v.toFixed(5)).toString();
  return parseFloat(v.toFixed(6)).toString();
}
function fmtBps(v, d = 1) {
  if (!isNum(v)) return '—';
  return v.toFixed(d) + ' bps';
}
function fmtLatency(us) {
  if (!isNum(us)) return '—';
  if (us < 1000) return us.toFixed(1) + ' µs';
  return (us / 1000).toFixed(2) + ' ms';
}
function clsOf(v) { return !isNum(v) ? 'neutral' : (v > 0 ? 'pos' : (v < 0 ? 'neg' : 'neutral')); }
function timeAgo(ns) {
  if (!ns) return '—';
  const ms = ns / 1e6;
  const sec = Math.max(0, (Date.now() - ms) / 1000);
  if (sec < 60) return sec.toFixed(sec < 10 ? 1 : 0) + 's ago';
  if (sec < 3600) return Math.floor(sec / 60) + 'm ago';
  if (sec < 86400) return (sec / 3600).toFixed(1) + 'h ago';
  return (sec / 86400).toFixed(1) + 'd ago';
}
function parseTs(iso) {
  if (!iso) return null;
  const d = new Date(iso);
  if (isNaN(d.getTime())) return null;
  return d;
}
function fmtTime(iso) {
  const d = parseTs(iso);
  if (!d) return '—';
  const now = new Date();
  const t = d.toLocaleTimeString('en-GB', { hour12: false });
  if (d.toDateString() === now.toDateString()) return t;
  return d.toLocaleDateString('en-US', { month: 'short', day: 'numeric' }) + ' ' + d.toLocaleTimeString('en-GB', { hour: '2-digit', minute: '2-digit', hour12: false });
}
function fmtDateTime(iso) {
  const d = parseTs(iso);
  if (!d) return '—';
  return d.toLocaleDateString('en-US', { month: 'short', day: 'numeric', year: 'numeric' }) + ' ' + d.toLocaleTimeString('en-GB', { hour12: false });
}
function fmtDuration(sec) {
  if (!isNum(sec)) return '—';
  sec = Math.max(0, Math.round(sec));
  if (sec < 60) return sec + 's';
  if (sec < 3600) return Math.floor(sec / 60) + 'm ' + (sec % 60) + 's';
  if (sec < 86400) return Math.floor(sec / 3600) + 'h ' + Math.floor((sec % 3600) / 60) + 'm';
  return Math.floor(sec / 86400) + 'd ' + Math.floor((sec % 86400) / 3600) + 'h';
}
function regimeBadge(regime) {
  const r = regime || '—';
  let c = 'blue';
  if (r === 'TREND_UP') c = 'green';
  else if (r === 'TREND_DOWN') c = 'red';
  else if (r === 'VOLATILE') c = 'amber';
  else if (r === 'CALM_RANGE') c = 'blue';
  return `<span class="badge ${c}">${esc(r)}</span>`;
}
function actionBadge(action) {
  if (action === 'LONG') return '<span class="badge green">LONG</span>';
  if (action === 'SHORT') return '<span class="badge red">SHORT</span>';
  return '<span class="badge dim">HOLD</span>';
}
function sideBadge(side) {
  return side === 'LONG' ? '<span class="badge green">LONG</span>' : (side === 'SHORT' ? '<span class="badge red">SHORT</span>' : '<span class="badge dim">FLAT</span>');
}
function sevBadge(sev) {
  const s = sev || 'info';
  let c = 'blue';
  if (s === 'warning') c = 'amber';
  else if (s === 'error' || s === 'critical') c = 'red';
  return `<span class="badge ${c}">${esc(s.toUpperCase())}</span>`;
}
function agentShortName(name) {
  const s = String(name || '');
  if (s.includes('ai-DEEPSEEK-STRATEGIST')) return 'AS';
  if (s.includes('ai-DEEPSEEK-RISK')) return 'AR';
  if (s.includes('RISK')) return 'RK';
  if (s.includes('EXEC')) return 'EX';
  if (s.includes('META')) return 'MT';
  if (s.includes('BTC')) return 'BT';
  if (s.includes('ETH')) return 'ET';
  if (s.includes('SOL')) return 'SO';
  if (s.includes('SPY')) return 'SP';
  if (s.includes('QQQ')) return 'QQ';
  return s.slice(0, 2).toUpperCase();
}
function positionValue(pos) { return (pos && pos.status !== 'FLAT') ? pos : null; }

const FOOTNOTE = `<div class="footnote">
  KESTREL paper-trading cockpit. Crypto uses live Kraken Derivatives data with an internal in-memory perp paper ledger (fees &amp; slippage modeled); options use Alpaca paper execution on the indicative feed (no OPRA entitlement).
  Self-improvement is bounded by deterministic risk and cost gates. Nothing here guarantees profit; simulated/paper results do not predict live performance.
</div>`;

/* ------------------------------------------------------------------ */
/* polling                                                             */
/* ------------------------------------------------------------------ */

async function fetchJson(url, options = {}, timeoutMs = 6000) {
  const ctrl = new AbortController();
  const timer = setTimeout(() => ctrl.abort(), timeoutMs);
  try {
    const res = await fetch(url, { cache: 'no-store', signal: ctrl.signal, ...options });
    const text = await res.text();
    let body = null;
    try { body = text ? JSON.parse(text) : null; } catch (_) { body = null; }
    if (!res.ok) throw new Error((body && (body.error || body.message)) || ('HTTP ' + res.status));
    return body;
  } finally {
    clearTimeout(timer);
  }
}

function pushHistory(d) {
  for (const a of d.assets || []) {
    const h = state.priceHistory[a.asset];
    if (!h) continue;
    const px = a.market && a.market.mark > 0 ? a.market.mark : (a.market ? a.market.last : 0);
    if (px > 0) {
      h.push(px);
      if (h.length > 240) h.shift();
    }
  }
}

async function poll() {
  try {
    const d = await fetchJson('/api/state');
    state.data = d;
    state.fetchFailures = 0;
    state.lastSuccess = Date.now();
    pushHistory(d);
    renderHeader(d);
    renderTicker(d);
    renderAlertsDrawer(d);
    renderView(d);
  } catch (err) {
    state.fetchFailures++;
    updateConnection(false, err);
  }
}

async function pollHealth() {
  try {
    state.health = await fetchJson('/api/health');
    if (state.data) renderHeader(state.data);
  } catch (_) { /* handled by state poll */ }
}

function updateConnection(ok, err) {
  const dot = $('#live-dot');
  if (dot) {
    dot.classList.toggle('offline', !ok);
    dot.title = ok ? 'Connected to KESTREL engine' : ('Connection lost: ' + (err && err.message ? err.message : 'unknown error'));
  }
  let banner = $('#offline-banner');
  if (!ok) {
    if (!banner) {
      banner = document.createElement('div');
      banner.id = 'offline-banner';
      banner.className = 'offline-banner';
      banner.textContent = 'Connection to KESTREL engine lost — retrying…';
      const view = $('#view');
      view.parentNode.insertBefore(banner, view);
    }
  } else if (banner) {
    banner.remove();
  }
}

/* ------------------------------------------------------------------ */
/* header, ticker strip, alerts drawer                                 */
/* ------------------------------------------------------------------ */

function renderHeader(d) {
  $('#top-version').textContent = 'v' + (d.version || '');
  $('#top-sub').textContent = `${d.mode === 'live' ? 'Live' : 'Paper'} trading • crypto perps + US options`;
  const chips = [];
  chips.push(`<span class="chip ${d.mode === 'paper' ? 'amber' : 'red'}">${esc((d.mode || '').toUpperCase())} MODE</span>`);
  if (d.market.open) chips.push('<span class="chip green"><span class="pulse"></span>MARKET OPEN</span>');
  else chips.push(`<span class="chip muted" title="${esc(d.market.status)}">MARKET CLOSED</span>`);
  chips.push(`<span class="chip ${d.risk.halt_new_entries ? 'red' : 'blue'}" title="${esc(d.risk.halt_reason || 'New entries permitted when edge and risk gates pass')}">RISK ×${(d.risk.multiplier || 0).toFixed(2)}${d.risk.halt_new_entries ? ' • HALT' : ''}</span>`);
  chips.push(`<span class="chip purple"><span class="pulse" style="animation-duration:2.8s"></span>AI ${d.ai.busy ? 'THINKING' : (d.ai.enabled ? 'ACTIVE' : 'OFF')}</span>`);
  if (state.health) chips.push(`<span class="chip ${state.health.db_connected ? 'green' : 'red'}">DB ${state.health.db_connected ? 'ONLINE' : 'OFFLINE'}</span>`);
  chips.push(`<span class="chip muted">UPTIME ${fmtDuration(d.uptime_s)}</span>`);
  $('#top-chips').innerHTML = chips.join('');

  $('#top-equity').textContent = fmtUsd(d.totals.equity);
  const pnl = d.totals.pnl_total;
  const pnlPct = d.totals.initial_equity > 0 ? pnl / d.totals.initial_equity * 100 : 0;
  const pnlEl = $('#top-pnl');
  pnlEl.className = 'top-equity-delta ' + clsOf(pnl);
  pnlEl.textContent = `${fmtUsdSigned(pnl)} (${fmtPct(pnlPct, 2, true)})`;

  const bc = $('#bell-count');
  if (d.alerts_unack > 0) { bc.textContent = d.alerts_unack > 99 ? '99+' : String(d.alerts_unack); bc.classList.remove('hidden'); }
  else bc.classList.add('hidden');
  const dot = $('#live-dot');
  dot.classList.remove('offline');
  dot.title = 'Connected to KESTREL engine';
  updateConnection(true);
}

function renderTicker(d) {
  const el = $('#ticker-strip');
  el.innerHTML = (d.assets || []).map(a => {
    const pos = positionValue(a.position);
    const sc = a.strategy.score || 0;
    const cls = a.strategy.action === 'LONG' ? 'long' : (a.strategy.action === 'SHORT' ? 'short' : 'flat');
    const posTxt = pos ? `<span class="ticker-pos">${esc(pos.side)} ${fmtQty(pos.qty)}</span>` : '';
    const name = a.asset;
    return `<div class="ticker-item" data-goto="${a.is_option ? 'options' : 'crypto'}" style="cursor:pointer" title="${esc(a.name)} • ${esc(a.indicator.name)}">
      <span class="ticker-sym">${esc(name)}</span>
      <span class="ticker-pos" style="color:var(--text-3)">${esc(a.strategy_name)}</span>
      <span class="ticker-px">$${fmtPrice(a.market.mark || a.market.last)}</span>
      <span class="ticker-score ${cls}">${sc >= 0 ? '+' : ''}${sc.toFixed(2)}</span>
      ${posTxt}
    </div>`;
  }).join('');
}

function alertItemHtml(a, compact = false) {
  const sev = a.severity || 'info';
  return `<div class="alert-item ${a.acknowledged ? '' : 'unack'}">
    <span class="alert-sev ${esc(sev)}"></span>
    <div class="alert-main">
      <div class="alert-title">${esc(a.title)} ${a.acknowledged ? '<span class="badge dim">READ</span>' : '<span class="badge blue">NEW</span>'} ${sevBadge(sev)}</div>
      <div class="alert-msg">${esc(a.message)}</div>
      <div class="alert-meta">${esc(a.source)} • ${fmtDateTime(a.ts_iso)} • ${timeAgo(a.ts)}</div>
    </div>
  </div>`;
}

function renderAlertsDrawer(d) {
  const alerts = d.alerts || [];
  $('#drawer-sub').textContent = `${d.alerts_unack || 0} unread • ${alerts.length} recent`;
  const body = $('#drawer-body');
  body.innerHTML = alerts.length ? alerts.slice(0, 80).map(a => alertItemHtml(a)).join('') : '<div class="empty">No alerts yet.</div>';
  $('#ack-all-btn').disabled = !(d.alerts_unack > 0);
}

function openDrawer() {
  state.drawerOpen = true;
  $('#alert-drawer').classList.add('open');
  $('#alert-drawer').setAttribute('aria-hidden', 'false');
  $('#drawer-backdrop').classList.add('open');
}
function closeDrawer() {
  state.drawerOpen = false;
  $('#alert-drawer').classList.remove('open');
  $('#alert-drawer').setAttribute('aria-hidden', 'true');
  $('#drawer-backdrop').classList.remove('open');
}

/* ------------------------------------------------------------------ */
/* shared widgets                                                      */
/* ------------------------------------------------------------------ */

function gaugeHtml(score, eff, extra = '') {
  const s = isNum(score) ? Math.max(-1, Math.min(1, score)) : 0;
  const e = isNum(eff) ? Math.max(0, Math.min(1, Math.abs(eff))) : 0;
  const fillLeft = s >= 0 ? 50 : 50 - Math.abs(s) * 50;
  const fillWidth = Math.abs(s) * 50;
  const fillCls = s >= 0 ? 'long' : 'short';
  const scoreCls = s > 0 ? 'pos' : (s < 0 ? 'neg' : 'neutral');
  const posMark = 50 + e * 50;
  const negMark = 50 - e * 50;
  return `
    <div class="gauge-wrap">
      <div class="gauge-head">
        <div class="gauge-score ${scoreCls}">${s >= 0 ? '+' : ''}${s.toFixed(3)}</div>
        <div class="gauge-thr">eff thr ±${e.toFixed(3)}${extra}</div>
      </div>
      <div class="gauge" title="Composite score vs effective threshold">
        <div class="gauge-center"></div>
        <div class="gauge-fill ${fillCls}" style="left:${fillLeft}%;width:${fillWidth}%"></div>
        <div class="gauge-mark" style="left:${posMark}%"></div>
        <div class="gauge-mark neg" style="left:${negMark}%"></div>
      </div>
      <div class="gauge-legend">
        <span>Score <b>${s >= 0 ? '+' : ''}${s.toFixed(3)}</b></span>
        <span>Eff threshold <b>±${e.toFixed(3)}</b></span>
        <span>Direction <b>${s >= 0.0001 ? 'LONG' : (s <= -0.0001 ? 'SHORT' : 'FLAT')}</b></span>
      </div>
    </div>`;
}

function compsHtml(a) {
  const comps = a.comps || [];
  const labels = a.comp_labels || [];
  const weights = a.policy && a.policy.weights ? a.policy.weights : [];
  if (!comps.length) return '';
  return `<div class="comps">` + comps.map((v, i) => {
    const val = Math.max(-1, Math.min(1, isNum(v) ? v : 0));
    const width = Math.abs(val) * 50;
    const left = val >= 0 ? 50 : 50 - width;
    const color = val >= 0 ? 'var(--green)' : 'var(--red)';
    const w = isNum(weights[i]) ? weights[i].toFixed(2) : '—';
    return `<div class="comp-row" title="${esc(labels[i] || '')} • weight ${w}">
      <span class="comp-label">${esc(labels[i] || ('C' + i))}</span>
      <span class="comp-bar"><span class="mid"></span><span class="fill" style="left:${left}%;width:${width}%;background:${color}"></span></span>
      <span class="comp-val">${val >= 0 ? '+' : ''}${val.toFixed(2)}</span>
    </div>`;
  }).join('') + `</div>`;
}

function policyWeightsHtml(a) {
  const p = a.policy; if (!p || !p.weights) return '';
  const labels = p.comp_labels || a.comp_labels || [];
  return `<div class="keyline" style="margin-top:10px;gap:6px">` + p.weights.map((w, i) =>
    `<span class="badge dim" title="${esc(labels[i] || '')}">${esc((labels[i] || ('C' + i)).split(' ')[0])} ${isNum(w) ? w.toFixed(2) : '—'}</span>`
  ).join('') + `</div>`;
}

function positionHtml(pos, isOption) {
  if (!pos) {
    return `<div class="position-box"><div class="position-head"><span class="badge dim">FLAT</span><span class="position-title">No open position</span></div><div class="hint">Deterministic cost gate + edge threshold must clear before an order is emitted.</div></div>`;
  }
  const u = pos.unrealized || 0;
  const extra = isOption ? `
    <div class="k">Contract</div><div class="v">${esc(pos.option_symbol || '—')}</div>
    <div class="k">Limit</div><div class="v">${fmtUsd(pos.pending_limit)}</div>
    <div class="k">Broker order</div><div class="v">${esc(pos.broker_order_id || '—')}</div>` : '';
  return `<div class="position-box open">
    <div class="position-head">
      ${sideBadge(pos.side)}
      <span class="position-title">${escapePosTitle(pos)}</span>
      <span class="badge ${pos.probe ? 'amber' : 'blue'}">${pos.probe ? 'PROBE' : 'ARM ' + (pos.arm ?? 0)}</span>
      <span class="badge dim">${esc(pos.status)}</span>
    </div>
    <div class="position-grid">
      <div class="k">Quantity</div><div class="v">${fmtQty(pos.qty)}</div>
      <div class="k">Entry</div><div class="v">$${fmtPrice(pos.entry_price)}</div>
      <div class="k">Mark</div><div class="v">$${fmtPrice(pos.mark_price)}</div>
      <div class="k">Unrealized PnL</div><div class="v ${clsOf(u)}">${fmtUsdSigned(u)} (${fmtPct(pos.unrealized_pct, 2, true)})</div>
      <div class="k">Notional</div><div class="v">${fmtUsd(pos.notional)}</div>
      <div class="k">Stop / Target</div><div class="v">$${fmtPrice(pos.stop_price)} / $${fmtPrice(pos.target_price)}</div>
      <div class="k">Best / Trail</div><div class="v">$${fmtPrice(pos.best_price)} / $${fmtPrice(pos.trail_price)}</div>
      <div class="k">Hold time</div><div class="v">${fmtDuration(pos.hold_s)}</div>
      <div class="k">Entry score</div><div class="v">${(pos.entry_score ?? 0).toFixed(3)}</div>
      <div class="k">Entry edge</div><div class="v">${fmtBps(pos.entry_edge_bps)} / ${fmtBps(pos.entry_cost_bps)}</div>
      <div class="k">Strategy</div><div class="v">${esc(pos.strategy || '—')}</div>
      <div class="k">Agent</div><div class="v">${esc(pos.agent || '—')}</div>
      ${extra}
      ${pos.exit_reason ? `<div class="k">Exit reason</div><div class="v amber">${esc(pos.exit_reason)}</div>` : ''}
    </div>
  </div>`;
}
function escapePosTitle(pos) {
  if (pos.option_symbol) return esc(pos.option_symbol);
  return `${esc(pos.strategy || 'Position')} • opened ${fmtTime(pos.open_iso)}`;
}

function metricRow(label, valueHtml) {
  return `<div class="metric"><span class="metric-label">${label}</span><span class="metric-value">${valueHtml}</span></div>`;
}

/* ------------------------------------------------------------------ */
/* view router                                                         */
/* ------------------------------------------------------------------ */

function renderView(d) {
  const view = $('#view');
  let html = '';
  switch (state.activeTab) {
    case 'overview': html = renderOverview(d); break;
    case 'crypto': html = renderCrypto(d); break;
    case 'options': html = renderOptions(d); break;
    case 'agents': html = renderAgents(d); break;
    case 'trades': html = renderTrades(d); break;
    case 'intelligence': html = renderIntelligence(d); break;
    case 'tune': html = renderTune(d); break;
    case 'lottery': html = renderLottery(d); break;
    case 'system': html = renderSystem(d); break;
    default: html = renderOverview(d);
  }
  view.innerHTML = html + FOOTNOTE;
  if (state.activeTab === 'overview') drawEquityChart(d);
  if (state.activeTab === 'crypto') drawSparklines();
}

/* ------------------------------------------------------------------ */
/* OVERVIEW                                                            */
/* ------------------------------------------------------------------ */

function renderOverview(d) {
  const t = d.totals, c = d.crypto, o = d.options;
  const exposure = (c.exposure || 0) + (o.exposure || 0);
  const expPct = t.equity > 0 ? exposure / t.equity * 100 : 0;
  const retPct = t.initial_equity > 0 ? t.pnl_total / t.initial_equity * 100 : 0;
  const kpis = [
    { cls: '', label: 'Total equity', value: fmtUsd(t.equity), sub: `Initial ${fmtUsd(t.initial_equity)}`, vcls: '' },
    { cls: t.pnl_total >= 0 ? 'green' : 'red', label: 'Net P&L', value: fmtUsdSigned(t.pnl_total), sub: `Return ${fmtPct(retPct, 2, true)}`, vcls: clsOf(t.pnl_total) },
    { cls: 'green', label: 'Realized P&L', value: fmtUsdSigned(t.realized), sub: `${t.trades} closed trade${t.trades === 1 ? '' : 's'}`, vcls: clsOf(t.realized) },
    { cls: '', label: 'Unrealized P&L', value: fmtUsdSigned(t.unrealized), sub: `Open exposure ${fmtUsd(exposure)} (${expPct.toFixed(1)}%)`, vcls: clsOf(t.unrealized) },
    { cls: 'amber', label: 'Fees paid', value: fmtUsd(t.fees), sub: `Gross closed ${fmtUsdSigned(t.gross_closed)}`, vcls: '' },
    { cls: '', label: 'Win rate', value: t.trades > 0 ? t.win_rate.toFixed(1) + '%' : '—', sub: `W ${t.wins} • L ${t.losses}`, vcls: t.trades > 0 ? (t.win_rate >= 50 ? 'pos' : 'neg') : '' },
    { cls: 'purple', label: 'AI reflections', value: String(d.ai.runs), sub: `${d.ai.ok} ok • ${d.ai.errors} errors`, vcls: '' },
  ];
  const kpiHtml = kpis.map(k => `<div class="kpi ${k.cls}"><div class="kpi-label">${k.label}</div><div class="kpi-value ${k.vcls}">${k.value}</div><div class="kpi-sub">${k.sub}</div></div>`).join('');

  const curve = d.equity_curve || [];
  const chartHtml = curve.length >= 2
    ? `<div class="chart-wrap"><canvas id="equity-canvas"></canvas></div>`
    : `<div class="chart-wrap"><div class="chart-empty">Collecting equity samples — the curve appears after the first few periodic snapshots.</div></div>`;

  const radarRows = (d.assets || []).map(a => {
    const st = a.strategy;
    const block = st.block_reason || '—';
    return `<tr>
      <td><b>${esc(a.asset)}</b></td>
      <td>${actionBadge(st.action)}</td>
      <td class="num ${clsOf(st.score)}">${st.score >= 0 ? '+' : ''}${st.score.toFixed(3)}</td>
      <td class="num">±${st.effective_threshold.toFixed(3)}</td>
      <td class="num">${fmtBps(st.edge_bps)}</td>
      <td>${regimeBadge(st.regime)}</td>
      <td class="wrap dim" style="min-width:200px">${esc(block)}</td>
    </tr>`;
  }).join('');

  const openPositions = (d.assets || []).filter(a => positionValue(a.position));
  const posHtml = openPositions.length ? openPositions.map(a => {
    const p = a.position;
    return `<div style="display:flex;align-items:center;gap:10px;padding:9px 0;border-bottom:1px solid var(--border-soft)">
      <span class="badge blue" style="min-width:44px;justify-content:center">${esc(a.asset)}</span>
      ${sideBadge(p.side)}
      <div style="min-width:0;flex:1">
        <div class="bold small">${fmtQty(p.qty)} @ $${fmtPrice(p.entry_price)} ${p.option_symbol ? '• ' + esc(p.option_symbol) : ''}</div>
        <div class="hint">${esc(p.agent || '')} • ${fmtDuration(p.hold_s)} • mark $${fmtPrice(p.mark_price)}</div>
      </div>
      <div class="mono ${clsOf(p.unrealized)}" style="text-align:right">${fmtUsdSigned(p.unrealized)}<div class="hint">${fmtPct(p.unrealized_pct, 2, true)}</div></div>
    </div>`;
  }).join('') : '<div class="empty">Flat across all five markets.</div>';

  const recentAlerts = (d.alerts || []).slice(0, 5);
  const alertsHtml = recentAlerts.length ? recentAlerts.map(a => alertItemHtml(a)).join('') : '<div class="empty">No alerts yet.</div>';

  const lastRefl = d.reflections && d.reflections.length ? d.reflections[0] : null;
  const aiPanel = `
    <div class="keyline" style="margin-bottom:10px">
      <span class="badge purple">${esc(d.ai.model)}</span>
      <span class="badge ${d.ai.busy ? 'amber' : 'blue'}">${esc(d.ai.status || (d.ai.busy ? 'thinking' : 'idle'))}</span>
    </div>
    <div class="stat-list" style="margin-top:0">
      <div class="stat-row"><span class="k">Reflections run</span><span class="v">${d.ai.runs} (${d.ai.ok} ok / ${d.ai.errors} err)</span></div>
      <div class="stat-row"><span class="k">Last strategist</span><span class="v">${d.ai.last_strategist_ns ? timeAgo(d.ai.last_strategist_ns) : 'pending'}</span></div>
      <div class="stat-row"><span class="k">Last risk critic</span><span class="v">${d.ai.last_risk_ns ? timeAgo(d.ai.last_risk_ns) : 'pending'}</span></div>
      <div class="stat-row"><span class="k">Risk multiplier</span><span class="v">×${(d.risk.multiplier || 0).toFixed(2)}</span></div>
    </div>
    ${lastRefl ? `<div class="agent-summary" style="margin-top:12px"><div class="small dim" style="margin-bottom:4px">${esc(lastRefl.agent)} • ${timeAgo(lastRefl.ts)} • ${lastRefl.ok ? (lastRefl.applied ? 'applied changes' : 'no changes') : 'failed'}</div>${esc(lastRefl.summary)}</div>` : '<div class="hint" style="margin-top:12px">Scheduled reflections will appear here after the AI reviews live performance.</div>'}
    <div class="keyline" style="margin-top:12px">
      <button class="btn btn-sm primary" data-goto="intelligence">Open Intelligence</button>
      <button class="btn btn-sm purple" data-action="trigger-ai" data-kind="risk">Trigger Risk Review</button>
    </div>`;

  const recentTrades = (d.trades || []).slice(0, 8);
  const tradesHtml = recentTrades.length ? recentTrades.map(t => `<tr class="${t.pnl_net >= 0 ? 'row-pos' : 'row-neg'}">
      <td class="dim">${fmtTime(t.exit_iso)}</td>
      <td><b>${esc(t.asset)}</b> <span class="badge dim">${esc(t.sleeve)}</span></td>
      <td>${sideBadge(t.side)}</td>
      <td>${esc(t.strategy)}</td>
      <td class="num">${fmtQty(t.qty)}</td>
      <td class="num">$${fmtPrice(t.entry_price)} → $${fmtPrice(t.exit_price)}</td>
      <td class="num ${clsOf(t.pnl_net)}"><b>${fmtUsdSigned(t.pnl_net)}</b></td>
      <td class="num dim">${fmtUsd(t.fees)}</td>
      <td class="wrap dim">${esc(t.exit_reason)}</td>
    </tr>`).join('') : '<tr><td colspan="9"><div class="empty">No closed trades yet — entries appear as soon as an edge clears the cost gate.</div></td></tr>';

  return `
  <div class="grid kpi-grid">${kpiHtml}</div>

  <div class="panel mt">
    <div class="panel-head">
      <div><div class="panel-title">Equity curve</div><div class="panel-sub">Percent change from initial capital — total, crypto and options sleeves</div></div>
      <div class="chart-legend">
        <span class="lg"><span class="sw" style="background:#38bdf8"></span>Total</span>
        <span class="lg"><span class="sw" style="background:#fbbf24"></span>Crypto</span>
        <span class="lg"><span class="sw" style="background:#c084fc"></span>Options</span>
      </div>
    </div>
    <div class="panel-body">${chartHtml}</div>
  </div>

  <div class="sleeve-grid mt">
    ${sleevePanel(d, 'crypto', 'Crypto Perpetuals', c, 'Kraken Derivatives live data · in-memory perp paper ledger')}
    ${sleevePanel(d, 'options', 'US Options', o, d.options_account ? `${d.options_account.execution} · ${d.options_account.feed} feed · market ${d.market.open ? 'OPEN' : 'CLOSED'}` : '')}
  </div>

  <div class="grid two-col mt">
    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">Open positions</div><div class="panel-sub">${openPositions.length} active across crypto and options</div></div></div>
      <div class="panel-body" style="padding-top:4px;padding-bottom:6px">${posHtml}</div>
    </div>
    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">Strategy radar</div><div class="panel-sub">Live composite score vs effective threshold and cost gate</div></div></div>
      <div class="panel-body flush"><div class="table-wrap"><table class="data compact">
        <thead><tr><th>Asset</th><th>Action</th><th class="num">Score</th><th class="num">Eff. thr</th><th class="num">Edge</th><th>Regime</th><th>Status / block reason</th></tr></thead>
        <tbody>${radarRows}</tbody>
      </table></div></div>
    </div>
  </div>

  <div class="grid two-col mt">
    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">AI agents</div><div class="panel-sub">Bounded self-improvement loop</div></div><div class="panel-body" style="padding:0"></div></div>
      <div class="panel-body">${aiPanel}</div>
    </div>
    <div class="panel">
      <div class="panel-head">
        <div><div class="panel-title">Recent alerts</div><div class="panel-sub">${d.alerts_unack || 0} unread</div></div>
        <button class="btn btn-sm" data-action="open-alerts">View all</button>
      </div>
      <div>${alertsHtml}</div>
    </div>
  </div>

  <div class="panel mt">
    <div class="panel-head">
      <div><div class="panel-title">Recent closed trades</div><div class="panel-sub">Newest first — net of modeled fees and slippage</div></div>
      <button class="btn btn-sm" data-goto="trades">All trades</button>
    </div>
    <div class="panel-body flush"><div class="table-wrap"><table class="data">
      <thead><tr><th>Exit</th><th>Asset</th><th>Side</th><th>Strategy</th><th class="num">Qty</th><th class="num">Entry → Exit</th><th class="num">Net P&amp;L</th><th class="num">Fees</th><th>Reason</th></tr></thead>
      <tbody>${tradesHtml}</tbody>
    </table></div></div>
  </div>`;
}

function sleevePanel(d, key, title, s, subtitle) {
  const pnl = s.equity - s.initial;
  const acct = key === 'options' ? d.options_account : null;
  const statusRows = key === 'options' && acct ? `
    <div class="stat-row"><span class="k">Broker equity / BP</span><span class="v">${fmtUsd(acct.broker_equity)} / ${fmtUsd(acct.buying_power)}</span></div>
    <div class="stat-row"><span class="k">Options data</span><span class="v ${acct.data_ok ? 'pos' : 'amber'}">${acct.data_ok ? 'streaming' : 'connecting'}</span></div>
    <div class="stat-row"><span class="k">Execution</span><span class="v">${esc(acct.execution)}</span></div>
    <div class="stat-row"><span class="k">Account</span><span class="v ${acct.ok ? 'pos' : 'neg'}" style="font-family:var(--sans);font-weight:500">${esc(acct.status)}</span></div>` : '';
  return `<div class="panel">
    <div class="panel-head">
      <div><div class="panel-title">${esc(title)}</div><div class="panel-sub">${esc(subtitle)}</div></div>
      <button class="btn btn-sm" data-goto="${key}">Details →</button>
    </div>
    <div class="panel-body">
      <div class="sleeve-head">
        <div>
          <div class="sleeve-eq">${fmtUsd(s.equity)}</div>
          <div class="small ${clsOf(pnl)}" style="margin-top:2px">${fmtUsdSigned(pnl)} (${fmtPct(s.initial > 0 ? pnl / s.initial * 100 : 0, 2, true)}) since inception</div>
        </div>
        <div style="text-align:right">
          <div class="badge ${s.trades > 0 ? (s.win_rate >= 50 ? 'green' : 'amber') : 'dim'}">${s.trades} trades • ${s.win_rate.toFixed(0)}% win</div>
          <div class="hint" style="margin-top:5px">Peak ${fmtUsd(s.peak)}</div>
        </div>
      </div>
      <div class="stat-list">
        <div class="stat-row"><span class="k">Realized</span><span class="v ${clsOf(s.realized)}">${fmtUsdSigned(s.realized)}</span></div>
        <div class="stat-row"><span class="k">Unrealized</span><span class="v ${clsOf(s.unrealized)}">${fmtUsdSigned(s.unrealized)}</span></div>
        <div class="stat-row"><span class="k">Exposure</span><span class="v">${fmtUsd(s.exposure)} (${(s.exposure_pct || 0).toFixed(1)}%)</span></div>
        <div class="stat-row"><span class="k">Fees paid</span><span class="v">${fmtUsd(s.fees)}</span></div>
        <div class="stat-row"><span class="k">Wins / Losses</span><span class="v"><span class="pos">${s.wins}W</span> / <span class="neg">${s.trades - s.wins}L</span></span></div>
        <div class="stat-row"><span class="k">Day start</span><span class="v">${fmtUsd(s.day_start)}</span></div>
        ${statusRows}
      </div>
      <div class="hint" style="margin-top:10px">${esc(s.venue)}</div>
    </div>
  </div>`;
}

/* ------------------------------------------------------------------ */
/* CRYPTO                                                              */
/* ------------------------------------------------------------------ */

function renderCrypto(d) {
  const c = d.crypto;
  const pnl = c.equity - c.initial;
  const exposure = c.exposure || 0;
  const kpis = [
    { label: 'Crypto equity', value: fmtUsd(c.equity), sub: `${fmtUsdSigned(pnl)} (${fmtPct(c.initial > 0 ? pnl / c.initial * 100 : 0, 2, true)})`, cls: pnl >= 0 ? 'green' : 'red', vcls: clsOf(pnl) },
    { label: 'Unrealized', value: fmtUsdSigned(c.unrealized), sub: `Exposure ${fmtUsd(exposure)} (${(c.exposure_pct || 0).toFixed(1)}%)`, cls: '', vcls: clsOf(c.unrealized) },
    { label: 'Realized', value: fmtUsdSigned(c.realized), sub: `${c.trades} closed • ${c.wins}W / ${c.trades - c.wins}L`, cls: 'green', vcls: clsOf(c.realized) },
    { label: 'Fees paid', value: fmtUsd(c.fees), sub: `$${(d.costs.crypto_fee_bps)} fee + ${d.costs.crypto_slippage_bps} slip bps/side`, cls: 'amber', vcls: '' },
    { label: 'Hot-path latency', value: fmtLatency(d.latency.engine_ema_us), sub: `max ${fmtLatency(d.latency.engine_max_us)} • ${d.latency.decisions} decisions`, cls: 'purple', vcls: '' },
  ];
  const kpiHtml = kpis.map(k => `<div class="kpi ${k.cls}"><div class="kpi-label">${k.label}</div><div class="kpi-value ${k.vcls}">${k.value}</div><div class="kpi-sub">${k.sub}</div></div>`).join('');
  const cards = (d.assets || []).filter(a => !a.is_option).map(a => cryptoCard(a, d)).join('');
  return `
  <div class="grid kpi-grid">${kpiHtml}</div>
  <div class="section-head">
    <div><div class="section-title">Crypto perpetual strategies</div><div class="section-sub">Live Kraken Derivatives ticker → in-memory perp paper ledger. Each asset has its own invented indicator, policy and adaptive math.</div></div>
    <span class="badge amber">PAPER FILLS · LIVE DATA</span>
  </div>
  <div class="ticker-grid">${cards}</div>
  <div class="panel mt">
    <div class="panel-head"><div><div class="panel-title">Cost-aware edge gate</div><div class="panel-sub">Entries are only emitted when |score| × expected move clears fee + slippage + spread with a safety multiple</div></div></div>
    <div class="panel-body"><div class="hint">
      Modeled round-trip cost: <b>${(d.costs.crypto_roundtrip_bps || 0).toFixed(1)} bps</b> (${d.costs.crypto_fee_bps} bps fee + ${d.costs.crypto_slippage_bps} bps slippage per side). Each strategy maps score magnitude to expected move in bps, so the entry threshold has a hard cost floor:
      BTC ±0.21, ETH ±0.16, SOL ±0.10 at the default expected moves. When a strategy is idle, its effective threshold decays toward a probe floor so the system keeps sampling and learning without abandoning cost discipline.
    </div></div>
  </div>`;
}

function cryptoCard(a, d) {
  const m = a.market, st = a.strategy, p = a.policy;
  const tickAge = isNum(m.tick_age_ms) ? m.tick_age_ms / 1000 : null;
  const prev = m.prev_mark > 0 ? m.prev_mark : 0;
  const stepPct = prev > 0 ? (m.mark - prev) / prev * 100 : 0;
  return `<div class="panel asset-card">
    <div class="panel-body">
      <div class="asset-top">
        <div class="asset-sym">${esc(a.asset)}</div>
        <div>
          <div class="asset-title">${esc(a.name)} <span class="badge dim">${esc(a.strategy_name)}</span></div>
          <div class="asset-sub">${esc(a.stream_symbol)} · ${esc(a.venue)}</div>
        </div>
        <div class="asset-price">
          <div class="px">$${fmtPrice(m.mark || m.last)}</div>
          <div class="chg">${stepPct >= 0 ? '+' : ''}${stepPct.toFixed(3)}% last tick</div>
        </div>
      </div>
      <div class="indicator-box"><b>${esc(a.indicator.name)}</b> — ${esc(a.indicator.description)}</div>
      ${gaugeHtml(st.score, st.effective_threshold)}
      <div class="block-reason"><span class="dim">Status:</span> ${esc(st.block_reason || 'evaluating…')}</div>
      <div class="metric-grid">
        ${metricRow('Regime', regimeBadge(st.regime))}
        ${metricRow('Action', actionBadge(st.action))}
        ${metricRow('Edge / gate', `<span class="${st.edge_bps >= st.cost_gate_bps ? 'pos' : 'neutral'}">${fmtBps(st.edge_bps)}</span> <span class="dim">/ ${fmtBps(st.cost_gate_bps)}</span>`)}
        ${metricRow('Spread', fmtBps(st.spread_bps, 2))}
        ${metricRow('Volatility', fmtBps(st.vol_bps, 2))}
        ${metricRow('Stop / TP', `${fmtBps(st.stop_bps)} / ${fmtBps(st.tp_bps)}`)}
        ${metricRow('Bid / Ask', `$${fmtPrice(m.bid)} / $${fmtPrice(m.ask)}`)}
        ${metricRow('Feed lag', fmtLatency(m.latency_ema_us))}
        ${metricRow('Min hold / exit', `${isNum(p.min_hold_s) ? p.min_hold_s + 's' : '—'} / ±${(st.exit_threshold ?? 0).toFixed(2)}`)}
        ${metricRow('Policy version', `v${st.version}${st.ai_influenced ? ' <span class="badge purple">AI</span>' : ''}`)}
        ${metricRow('Tick age', tickAge === null ? '—' : tickAge.toFixed(1) + 's')}
      </div>
      <div class="small dim" style="margin-top:12px;text-transform:uppercase;letter-spacing:.07em;font-weight:700">Score components</div>
      ${compsHtml(a)}
      ${policyWeightsHtml(a)}
      ${positionHtml(positionValue(a.position), false)}
      <div class="spark-wrap"><canvas data-spark="${esc(a.asset)}" data-color="#38bdf8"></canvas></div>
    </div>
  </div>`;
}

/* ------------------------------------------------------------------ */
/* OPTIONS                                                             */
/* ------------------------------------------------------------------ */

function renderOptions(d) {
  const o = d.options, acct = d.options_account || {};
  const pnl = o.equity - o.initial;
  const kpis = [
    { label: 'Options equity', value: fmtUsd(o.equity), sub: `${fmtUsdSigned(pnl)} (${fmtPct(o.initial > 0 ? pnl / o.initial * 100 : 0, 2, true)})`, cls: pnl >= 0 ? 'green' : 'red', vcls: clsOf(pnl) },
    { label: 'Broker equity', value: fmtUsd(acct.broker_equity), sub: `Options BP ${fmtUsd(acct.options_buying_power)}`, cls: 'purple', vcls: '' },
    { label: 'Unrealized', value: fmtUsdSigned(o.unrealized), sub: `Premium exposure ${fmtUsd(o.exposure)} (${(o.exposure_pct || 0).toFixed(1)}%)`, cls: '', vcls: clsOf(o.unrealized) },
    { label: 'Realized', value: fmtUsdSigned(o.realized), sub: `${o.trades} closed • ${o.wins}W / ${o.trades - o.wins}L`, cls: 'green', vcls: clsOf(o.realized) },
    { label: 'Fees paid', value: fmtUsd(o.fees), sub: `$${d.costs.option_fee_per_contract.toFixed(2)} + $${d.costs.option_slippage_per_contract.toFixed(2)} per contract/side`, cls: 'amber', vcls: '' },
  ];
  const kpiHtml = kpis.map(k => `<div class="kpi ${k.cls}"><div class="kpi-label">${k.label}</div><div class="kpi-value ${k.vcls}">${k.value}</div><div class="kpi-sub">${k.sub}</div></div>`).join('');
  const cards = (d.assets || []).filter(a => a.is_option).map(a => optionCard(a, d)).join('');
  return `
  <div class="grid kpi-grid">${kpiHtml}</div>
  <div class="section-head">
    <div>
      <div class="section-title">US options strategies — SPY &amp; QQQ</div>
      <div class="section-sub">Alpaca paper execution · ${esc(acct.feed || '')} options feed · market ${d.market.open ? '<span class="pos">OPEN</span>' : '<span class="amber">CLOSED</span>'} ${d.market.status ? '— ' + esc(d.market.status) : ''}</div>
    </div>
    <div class="keyline">
      <span class="badge ${acct.ok ? 'green' : 'red'}">${esc(acct.status || 'account status unknown')}</span>
      <span class="badge ${acct.data_ok ? 'green' : 'amber'}">${acct.data_ok ? 'stream live' : 'stream connecting'}</span>
      <span class="badge purple">${esc(acct.execution || '')}</span>
    </div>
  </div>
  ${!d.market.open ? `<div class="panel" style="margin-bottom:16px"><div class="panel-body" style="display:flex;gap:10px;align-items:center;flex-wrap:wrap"><span class="badge amber">MARKET CLOSED</span><span class="hint">Options entries and exits are held until the US session opens. The option chain is pre-loaded and refreshed in the background; quotes shown are the latest available (${esc(acct.feed || 'indicative')} feed).</span></div></div>` : ''}
  <div class="ticker-grid">${cards}</div>
  <div class="panel mt">
    <div class="panel-head"><div><div class="panel-title">Options edge gate &amp; execution notes</div><div class="panel-sub">Expected premium move from underlying score × delta/gamma, minus theta drag, must clear spread + fees</div></div></div>
    <div class="panel-body"><div class="hint">
      For each underlying, the deterministic indicator score implies an expected spot move. That move is mapped through the near-ATM contract's delta and gamma to expected premium dollars, reduced by one-session theta drag. The trade is allowed only when expected premium edge exceeds the round-trip bid/ask spread plus $${(d.costs.option_fee_per_contract + d.costs.option_slippage_per_contract).toFixed(2)}/contract/side by the policy's safety multiple.
      Positions default to 1 contract (2 when the strongest risk arm is active), with live limits, stop, take-profit, trailing stop, time stop and signal-reversal exits. All orders route to the Alpaca paper account (${esc(acct.execution || '')}).
      <br><br><span class="dim">Data limitation: the supplied Alpaca key lacks OPRA entitlement, so the options stream and snapshots use the <b>${esc(acct.feed || 'indicative')}</b> feed (not NBBO/OPRA). Orders execute on Alpaca paper only.</span>
    </div></div>
  </div>`;
}

function optionContractHtml(c, a, selectedSlot) {
  if (!c) return `<div class="contract-card"><div class="hint">No contract loaded for this side yet — waiting for option chain refresh.</div></div>`;
  const sel = selectedSlot === c.slot;
  const isCall = c.type === 'C';
  return `<div class="contract-card ${sel ? 'sel' : ''}">
    <div class="contract-head">
      <span class="badge ${isCall ? 'green' : 'red'}">${isCall ? 'CALL' : 'PUT'}</span>
      <span class="contract-sym">${esc(c.symbol)}</span>
      <span class="badge dim">${esc(c.expiry)} · ${c.dte}d</span>
      <span class="badge ${c.quote_source === 'stream' ? 'green' : (c.quote_source === 'REST' ? 'blue' : 'dim')}">${esc(c.quote_source)}</span>
      ${sel ? '<span class="badge amber">SIGNAL SIDE</span>' : ''}
    </div>
    <div class="contract-prices">
      <span>Strike<b>${fmtPrice(c.strike)}</b></span>
      <span>Bid<b>$${fmtPrice(c.bid)}</b></span>
      <span>Ask<b>$${fmtPrice(c.ask)}</b></span>
      <span>Mid<b>$${fmtPrice(c.mid)}</b></span>
      <span>Last<b>$${fmtPrice(c.last)}</b></span>
      <span>Spread<b>${isNum(c.spread_pct) ? c.spread_pct.toFixed(1) + '%' : '—'}</b></span>
    </div>
    <div class="contract-prices">
      <span>Delta<b>${isNum(c.delta) ? c.delta.toFixed(3) : '—'}</b></span>
      <span>Gamma<b>${isNum(c.gamma) ? c.gamma.toFixed(4) : '—'}</b></span>
      <span>Theta<b>${isNum(c.theta) ? c.theta.toFixed(3) : '—'}</b></span>
      <span>Vega<b>${isNum(c.vega) ? c.vega.toFixed(3) : '—'}</b></span>
      <span>IV<b>${isNum(c.iv) ? (c.iv * 100).toFixed(1) + '%' : '—'}</b></span>
      <span>OI<b>${fmtQty(c.open_interest)}</b></span>
      <span>Quote age<b>${fmtDuration((c.quote_age_ms || 0) / 1000)}</b></span>
    </div>
  </div>`;
}

function optionCard(a, d) {
  const m = a.market, st = a.strategy, p = a.policy, acct = d.options_account || {};
  const spot = m.mark || m.last;
  const dirSlot = (st.score || 0) >= 0 ? 0 : 1;
  const contracts = a.contracts || [];
  const edgeOk = st.option_cost_bps > 0 && st.option_edge_bps >= st.option_cost_bps * (p.cost_mult || 1);
  const gatePct = st.option_cost_bps > 0 ? Math.min(100, st.option_edge_bps / (st.option_cost_bps * (p.cost_mult || 1) || 1) * 100) : 0;
  return `<div class="panel asset-card">
    <div class="panel-body">
      <div class="asset-top">
        <div class="asset-sym ${esc(a.asset.toLowerCase())}">${esc(a.asset)}</div>
        <div>
          <div class="asset-title">${esc(a.name)} <span class="badge dim">${esc(a.strategy_name)}</span></div>
          <div class="asset-sub">${esc(a.stream_symbol)} IEX underlying · Alpaca options</div>
        </div>
        <div class="asset-price">
          <div class="px">$${fmtPrice(spot)}</div>
          <div class="chg">spot (IEX)</div>
        </div>
      </div>
      <div class="indicator-box"><b>${esc(a.indicator.name)}</b> — ${esc(a.indicator.description)}</div>
      ${gaugeHtml(st.score, st.effective_threshold)}
      <div class="block-reason"><span class="dim">Status:</span> ${esc(st.block_reason || 'evaluating…')}</div>
      <div class="metric-grid">
        ${metricRow('Regime', regimeBadge(st.regime))}
        ${metricRow('Action', actionBadge(st.action))}
        ${metricRow('Option edge', `<span class="${edgeOk ? 'pos' : 'neutral'}">${st.option_cost_bps > 0 ? fmtBps(st.option_edge_bps, 0) : '—'}</span>`)}
        ${metricRow('Cost gate', st.option_cost_bps > 0 ? fmtBps(st.option_cost_bps * (p.cost_mult || 1), 0) : '—')}
        ${metricRow('Contract count', `${contracts.filter(Boolean).length} / 2`)}
        ${metricRow('Market', d.market.open ? '<span class="pos">OPEN</span>' : '<span class="amber">CLOSED</span>')}
        ${metricRow('Policy version', `v${st.version}${st.ai_influenced ? ' <span class="badge purple">AI</span>' : ''}`)}
        ${metricRow('Quote feed', esc(acct.feed || '—'))}
      </div>
      <div class="small dim" style="margin-top:12px;text-transform:uppercase;letter-spacing:.07em;font-weight:700">Option edge vs cost gate</div>
      <div class="gauge-wrap" style="margin-top:6px">
        <div class="gauge" title="Expected premium edge as % of required edge gate">
          <div class="gauge-fill long" style="left:0;width:${gatePct}%"></div>
        </div>
        <div class="gauge-legend">
          <span>Edge <b>${st.option_cost_bps > 0 ? fmtBps(st.option_edge_bps, 0) : '—'}</b></span>
          <span>Gate <b>${st.option_cost_bps > 0 ? fmtBps(st.option_cost_bps * (p.cost_mult || 1), 0) : '—'}</b></span>
          <span>Multiplier <b>×${(p.cost_mult || 0).toFixed(2)}</b></span>
        </div>
      </div>
      <div class="contracts-wrap">
        <div class="contracts-title">Option chain — near ATM ${st.score >= 0 ? 'call' : 'put'} side highlighted</div>
        ${optionContractHtml(contracts[0], a, dirSlot)}
        ${optionContractHtml(contracts[1], a, dirSlot)}
      </div>
      ${compsHtml(a)}
      ${positionHtml(positionValue(a.position), true)}
    </div>
  </div>`;
}

/* ------------------------------------------------------------------ */
/* AGENTS                                                              */
/* ------------------------------------------------------------------ */

function renderAgents(d) {
  const ai = d.ai;
  const banner = `<div class="ai-banner">
    <div>
      <div class="title">AI agents — ${esc(ai.model)}</div>
      <div class="sub">${esc(ai.status || (ai.busy ? 'thinking…' : 'idle'))} • ${ai.runs} reflections (${ai.ok} ok, ${ai.errors} errors) • last strategist ${ai.last_strategist_ns ? timeAgo(ai.last_strategist_ns) : 'pending'} • last risk ${ai.last_risk_ns ? timeAgo(ai.last_risk_ns) : 'pending'}</div>
    </div>
    <div class="actions">
      <button class="btn btn-sm primary" data-action="trigger-ai" data-kind="strat" ${!ai.enabled ? 'disabled' : ''}>Run Strategist Review</button>
      <button class="btn btn-sm purple" data-action="trigger-ai" data-kind="risk" ${!ai.enabled ? 'disabled' : ''}>Run Risk Review</button>
    </div>
  </div>`;
  const cards = (d.agents || []).map(a => agentCard(a)).join('');
  return `${banner}
  <div class="section-head">
    <div><div class="section-title">Agent roster</div><div class="section-sub">Deterministic strategy/risk/execution/meta agents run in-process on every tick; two DeepSeek AI agents review performance on a schedule and through bounded proposal interfaces.</div></div>
    <div class="keyline"><span class="badge blue">${(d.agents || []).filter(a => a.kind !== 'ai').length} deterministic</span><span class="badge purple">${(d.agents || []).filter(a => a.kind === 'ai').length} AI</span></div>
  </div>
  <div class="grid agents-grid">${cards}</div>`;
}

function agentCard(a) {
  const isAI = a.kind === 'ai';
  const tr = a.trades || 0;
  const wr = tr > 0 ? (a.wins / tr * 100).toFixed(0) + '%' : '—';
  let statsHtml = '';
  if (isAI) {
    statsHtml = `
      <div class="agent-stat"><div class="v">${a.runs}</div><div class="k">Reflections</div></div>
      <div class="agent-stat"><div class="v">${a.proposals}</div><div class="k">Proposals</div></div>
      <div class="agent-stat"><div class="v ${a.applied ? 'purple' : ''}">${a.applied}</div><div class="k">Applied</div></div>
      <div class="agent-stat"><div class="v">${a.avg_latency_us ? fmtLatency(a.avg_latency_us) : '—'}</div><div class="k">Avg latency</div></div>`;
  } else {
    statsHtml = `
      <div class="agent-stat"><div class="v">${a.decisions}</div><div class="k">Decisions</div></div>
      <div class="agent-stat"><div class="v">${tr}</div><div class="k">Trades</div></div>
      <div class="agent-stat"><div class="v">${wr}</div><div class="k">Win rate</div></div>
      <div class="agent-stat"><div class="v ${clsOf(a.net_pnl)}">${a.net_pnl ? fmtUsdSigned(a.net_pnl) : '—'}</div><div class="k">Net P&amp;L</div></div>`;
  }
  const attr = a.attributed_trades > 0 ? `<div class="small dim" style="margin-top:8px">Attributed P&amp;L <span class="${clsOf(a.attributed_pnl)}">${fmtUsdSigned(a.attributed_pnl)}</span> over ${a.attributed_trades} trade${a.attributed_trades === 1 ? '' : 's'}</span></div>` : '';
  const summary = a.last_summary ? `<div class="agent-summary">${esc(a.last_summary)}</div>` : '';
  const action = a.last_ai_action ? `<div class="hint" style="margin-top:8px"><span class="purple">Last action:</span> ${esc(a.last_ai_action)}</div>` : '';
  const mem = (a.memory || []).slice(0, 4).map(m => `<div class="mem-item"><span class="mk">${esc(m.kind)}</span>${esc(m.content)}</div>`).join('');
  return `<div class="panel agent-card ${isAI ? 'ai' : ''}">
    <div class="panel-body">
      <div class="agent-head">
        <div class="agent-avatar">${esc(agentShortName(a.name))}</div>
        <div style="min-width:0;flex:1">
          <div class="agent-name">${esc(a.name)}</div>
          <div class="agent-role">${esc(a.role)}</div>
          <div class="keyline" style="margin-top:7px">
            <span class="badge ${isAI ? 'purple' : 'blue'}">${isAI ? 'AI AGENT' : 'DETERMINISTIC'}</span>
            <span class="badge ${a.status === 'THINKING' ? 'amber' : 'dim'}">${esc(a.status || 'IDLE')}</span>
            ${isAI && a.model ? `<span class="badge dim">${esc(a.model)}</span>` : ''}
          </div>
        </div>
      </div>
      <div class="agent-caps">
        <div class="cap-row"><span class="cap-k">Skills</span><span class="cap-v">${esc(a.skills || '—')}</span></div>
        <div class="cap-row"><span class="cap-k">Tools</span><span class="cap-v">${esc(a.tools || '—')}</span></div>
        <div class="cap-row"><span class="cap-k">Knowledge</span><span class="cap-v">${esc(a.knowledge_ref || '—')}</span></div>
      </div>
      <div class="agent-stats">${statsHtml}</div>
      ${attr}
      <div class="hint" style="margin-top:8px">Last run: ${a.last_run_ns ? fmtDateTime(a.last_run_iso) + ' (' + timeAgo(a.last_run_ns) + ')' : '—'}${a.last_latency_us ? ' • latency ' + fmtLatency(a.last_latency_us) : ''}</div>
      ${action}
      ${summary}
      ${mem ? `<div class="mem-list">${mem}</div>` : ''}
    </div>
  </div>`;
}

/* ------------------------------------------------------------------ */
/* TRADES                                                              */
/* ------------------------------------------------------------------ */

const TRADE_FILTERS = [
  ['all', 'All'], ['crypto', 'Crypto'], ['options', 'Options'], ['wins', 'Wins'], ['losses', 'Losses'], ['probes', 'Probes'],
];

function filteredTrades(trades) {
  return (trades || []).filter(t => {
    switch (state.tradeFilter) {
      case 'crypto': return t.sleeve === 'crypto';
      case 'options': return t.sleeve === 'options';
      case 'wins': return t.pnl_net >= 0;
      case 'losses': return t.pnl_net < 0;
      case 'probes': return !!t.probe;
      default: return true;
    }
  });
}

function renderTrades(d) {
  const trades = filteredTrades(d.trades);
  const filters = TRADE_FILTERS.map(([k, label]) =>
    `<button class="btn btn-sm ${state.tradeFilter === k ? 'active' : ''}" data-action="trade-filter" data-filter="${k}">${label}</button>`).join('');
  const rows = trades.map(t => `<tr class="${t.pnl_net >= 0 ? 'row-pos' : 'row-neg'}">
    <td class="dim">${fmtTime(t.exit_iso)}</td>
    <td><b>${esc(t.asset)}</b></td>
    <td><span class="badge dim">${esc(t.sleeve)}</span></td>
    <td>${sideBadge(t.side)}${t.probe ? ' <span class="badge amber">PROBE</span>' : ''}</td>
    <td>${esc(t.strategy)}<div class="hint">${esc(t.agent)}</div></td>
    <td class="num">${fmtQty(t.qty)}</td>
    <td class="num">$${fmtPrice(t.entry_price)}</td>
    <td class="num">$${fmtPrice(t.exit_price)}</td>
    <td class="num">${fmtDuration((t.hold_ms || 0) / 1000)}</td>
    <td class="num">${fmtUsdSigned(t.pnl_gross)}</td>
    <td class="num dim">${fmtUsd(t.fees)}</td>
    <td class="num ${clsOf(t.pnl_net)}"><b>${fmtUsdSigned(t.pnl_net)}</b></td>
    <td class="num ${clsOf(t.return_pct)}">${fmtPct(t.return_pct, 2, true)}</td>
    <td class="wrap">${esc(t.exit_reason)}${t.option_symbol ? `<div class="hint mono">${esc(t.option_symbol)}</div>` : ''}</td>
    <td class="num dim">${t.entry_score >= 0 ? '+' : ''}${(t.entry_score ?? 0).toFixed(2)} → ${t.exit_score >= 0 ? '+' : ''}${(t.exit_score ?? 0).toFixed(2)}</td>
    <td class="dim mono" title="${esc(t.uid)}">${esc(t.uid ? t.uid.slice(-8) : '—')}</td>
  </tr>`).join('');
  return `
  <div class="section-head" style="margin-top:0">
    <div><div class="section-title">Executions &amp; closed trades</div><div class="section-sub">${trades.length} of ${(d.trades || []).length} recent trades shown • newest first • recorded in Postgres</div></div>
    <div class="filter-row">${filters}</div>
  </div>
  <div class="panel">
    <div class="panel-body flush"><div class="table-wrap">
      <table class="data">
        <thead><tr>
          <th>Exit time</th><th>Asset</th><th>Sleeve</th><th>Side</th><th>Strategy / Agent</th>
          <th class="num">Qty</th><th class="num">Entry</th><th class="num">Exit</th><th class="num">Hold</th>
          <th class="num">Gross</th><th class="num">Fees</th><th class="num">Net P&amp;L</th><th class="num">Return</th>
          <th>Exit reason</th><th class="num">Score e→x</th><th>Trade ID</th>
        </tr></thead>
        <tbody>${rows || `<tr><td colspan="16"><div class="empty">No trades match this filter.</div></td></tr>`}</tbody>
      </table>
    </div></div>
  </div>
  <div class="panel mt">
    <div class="panel-head"><div><div class="panel-title">Signal &amp; decision log</div><div class="panel-sub">Most recent strategy evaluations recorded by the engine (latest first)</div></div></div>
    <div class="panel-body flush"><div class="table-wrap" style="max-height:420px;overflow-y:auto">
      <table class="data compact">
        <thead><tr><th>Time</th><th>Asset</th><th>Agent</th><th>Action</th><th class="num">Score</th><th class="num">Thr</th><th class="num">Edge</th><th class="num">Cost</th><th>Regime</th><th>Note</th></tr></thead>
        <tbody>${(d.signals || []).slice(0, 60).map(s => `<tr>
          <td class="dim">${fmtTime(s.ts_iso)}</td>
          <td><b>${esc(s.asset)}</b></td>
          <td class="dim">${esc(s.agent)}</td>
          <td>${actionBadge(s.action)}</td>
          <td class="num ${clsOf(s.score)}">${s.score >= 0 ? '+' : ''}${s.score.toFixed(3)}</td>
          <td class="num">${s.threshold.toFixed(3)}</td>
          <td class="num">${fmtBps(s.edge_bps)}</td>
          <td class="num">${fmtBps(s.cost_bps)}</td>
          <td>${regimeBadge(s.regime)}</td>
          <td class="wrap dim">${esc(s.note)}</td>
        </tr>`).join('') || '<tr><td colspan="10"><div class="empty">No signals logged yet.</div></td></tr>'}</tbody>
      </table>
    </div></div>
  </div>`;
}

/* ------------------------------------------------------------------ */
/* INTELLIGENCE                                                        */
/* ------------------------------------------------------------------ */

function renderIntelligence(d) {
  const ai = d.ai;
  const banner = `<div class="ai-banner">
    <div>
      <div class="title">Recursive intelligence loop</div>
      <div class="sub">${esc(ai.model)} • ${esc(ai.status || 'idle')} • ${ai.runs} runs (${ai.ok} ok, ${ai.errors} errors) • bounded policy proposals reviewed against live P&amp;L, fees and regime context</div>
    </div>
    <div class="actions">
      <button class="btn btn-sm primary" data-action="trigger-ai" data-kind="strat" ${!ai.enabled ? 'disabled' : ''}>Run Strategist Review</button>
      <button class="btn btn-sm purple" data-action="trigger-ai" data-kind="risk" ${!ai.enabled ? 'disabled' : ''}>Run Risk Review</button>
    </div>
  </div>`;

  const reflections = (d.reflections || []);
  const reflHtml = reflections.length ? reflections.map(r => `<div class="reflection-card">
    <div class="reflection-head">
      <span class="badge purple">${esc(r.agent)}</span>
      <span class="badge dim">${esc(r.trigger)}</span>
      <span class="badge ${r.ok ? (r.applied ? 'green' : 'blue') : 'red'}">${r.ok ? (r.applied ? 'APPLIED' : 'REVIEWED') : 'FAILED'}</span>
      <span class="badge dim">${r.latency_ms} ms</span>
      <span class="dim small" style="margin-left:auto">${fmtDateTime(r.ts_iso)} • ${timeAgo(r.ts)}</span>
    </div>
    <div class="reflection-summary">${esc(r.summary)}</div>
    ${r.applied_text ? `<div class="reflection-applied">${esc(r.applied_text)}</div>` : ''}
    <div class="reflection-meta">#${r.seq} • model ${esc(r.model || '—')}</div>
  </div>`).join('') : `<div class="empty">No AI reflections yet. Scheduled strategist and risk reviews will appear here; you can also trigger one manually above.</div>`;

  const memories = [];
  for (const a of d.agents || []) {
    for (const m of a.memory || []) memories.push({ ...m, agent: a.name });
  }
  memories.sort((x, y) => (y.ts || 0) - (x.ts || 0));
  const memHtml = memories.length ? memories.slice(0, 20).map(m => `<div class="knowledge-item">
    <div class="knowledge-title"><span class="badge ${m.agent && m.agent.startsWith('ai-') ? 'purple' : 'blue'}">${esc(m.agent || '')}</span> <span class="badge dim">${esc(m.kind || '')}</span> <span class="dim small">importance ${isNum(m.importance) ? m.importance.toFixed(2) : '—'} • ${timeAgo(m.ts)}</span></div>
    <div class="knowledge-content" style="margin-top:6px">${esc(m.content)}</div>
  </div>`).join('') : '<div class="empty">No agent memories yet.</div>';

  const knowledge = (d.knowledge || []);
  const knowHtml = knowledge.length ? knowledge.map(k => `<div class="knowledge-item">
    <div class="knowledge-title">${esc(k.title)} <span class="badge dim">${esc(k.topic)}</span> <span class="badge blue">${esc(k.asset)}</span></div>
    <div class="knowledge-meta">#${k.id} • importance ${isNum(k.importance) ? k.importance.toFixed(2) : '—'} • tags ${esc(k.tags || '—')}</div>
    <div class="knowledge-content">${esc(k.content)}</div>
  </div>`).join('') : '<div class="empty">Knowledge base is empty.</div>';

  return `${banner}
  <div class="section-head">
    <div><div class="section-title">AI reflection log</div><div class="section-sub">Strategist and Risk Critic reviews of live paper performance — proposals are clamped by deterministic guardrails</div></div>
    <span class="badge dim">${reflections.length} stored</span>
  </div>
  <div class="panel"><div>${reflHtml}</div></div>

  <div class="grid two-col mt">
    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">Agent memory</div><div class="panel-sub">Lessons and observations carried into future prompts</div></div></div>
      <div style="max-height:520px;overflow-y:auto">${memHtml}</div>
    </div>
    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">Guardrails &amp; learning mechanics</div><div class="panel-sub">What AI can and cannot change</div></div></div>
      <div class="panel-body">
        <div class="stat-list" style="margin-top:0">
          <div class="stat-row"><span class="k">Threshold delta / review</span><span class="v">clamped ±0.03</span></div>
          <div class="stat-row"><span class="k">Weights</span><span class="v">clamped ±0.15, bounds [0, 2.5]</span></div>
          <div class="stat-row"><span class="k">Risk multiplier</span><span class="v">clamped [0.40, 1.50]</span></div>
          <div class="stat-row"><span class="k">Cost gate</span><span class="v">deterministic, non-bypassable</span></div>
          <div class="stat-row"><span class="k">Circuit breakers</span><span class="v">deterministic, sovereign</span></div>
          <div class="stat-row"><span class="k">Probe decay</span><span class="v">floors at cost-aware gate</span></div>
        </div>
        <div class="divider"></div>
        <div class="hint">
          <b>Deterministic self-improvement:</b> every closed trade updates strategy weights by a bounded gradient on component contributions, updates policy expectancy, evaluates UCB bandit arms over risk posture (probe / standard / conviction), and nudges per-regime threshold offsets. Inactivity decays the effective threshold toward a probe floor, bounded below by the cost-aware edge gate, so the system keeps sampling without trading negative-edge noise.<br><br>
          <b>AI self-improvement:</b> DeepSeek reviews the live snapshot, recent trades, policies and memories, then emits JSON proposals for threshold deltas, weight deltas, risk multiplier and lessons. The engine applies only bounded, clamped changes and records each reflection in Postgres (<span class="mono">ai_reflections</span>) and agent memory.
        </div>
      </div>
    </div>
  </div>

  <div class="section-head">
    <div><div class="section-title">Knowledge base</div><div class="section-sub">Seeded domain knowledge retrieved into agent context</div></div>
    <span class="badge dim">${knowledge.length} articles</span>
  </div>
  <div class="panel"><div style="max-height:560px;overflow-y:auto">${knowHtml}</div></div>`;
}

/* ------------------------------------------------------------------ */
/* SYSTEM & ALERTS                                                     */
/* ------------------------------------------------------------------ */

function renderSystem(d) {
  const feeds = (d.feeds || []).map(f => `<div class="panel feed-card">
    <div class="feed-head">
      <span class="status-dot ${f.connected ? 'on' : (f.ever_connected ? 'off' : '')}"></span>
      <div class="feed-name">${esc(f.name)}</div>
      <span class="badge ${f.connected ? 'green' : (f.ever_connected ? 'red' : 'dim')}" style="margin-left:auto">${f.connected ? 'CONNECTED' : (f.ever_connected ? 'DISCONNECTED' : 'CONNECTING')}</span>
    </div>
    <div class="feed-url">${esc(f.url || '')}</div>
    <div class="feed-sub">${esc(f.subscriptions || 'subscription pending')}</div>
    <div class="metric-grid">
      ${metricRow('Messages', String(f.msg_count || 0))}
      ${metricRow('Reconnects', String(f.reconnects || 0))}
      ${metricRow('Last message', f.last_msg_ns ? timeAgo(f.last_msg_ns) : '—')}
      ${metricRow('Last connect', f.last_connect_ns ? timeAgo(f.last_connect_ns) : '—')}
    </div>
    ${f.last_error ? `<div class="feed-err">${esc(f.last_error)}</div>` : ''}
  </div>`).join('');

  const acct = d.options_account || {};
  const r = d.risk, c = d.costs, l = d.latency, t = d.totals;

  const alertRows = (d.alerts || []).map(a => alertItemHtml(a)).join('') || '<div class="empty">No alerts yet.</div>';

  return `
  <div class="section-head" style="margin-top:0">
    <div><div class="section-title">Data feeds &amp; connectivity</div><div class="section-sub">Live Kraken Derivatives WebSocket, Alpaca IEX stock stream, Alpaca options MessagePack stream, REST clock/account/chain manager</div></div>
  </div>
  <div class="grid two-col">${feeds}</div>

  <div class="grid two-col mt">
    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">Risk &amp; market state</div><div class="panel-sub">Deterministic portfolio controls</div></div></div>
      <div class="panel-body">
        <div class="stat-list" style="margin-top:0">
          <div class="stat-row"><span class="k">Risk multiplier</span><span class="v">×${(r.multiplier || 0).toFixed(2)}</span></div>
          <div class="stat-row"><span class="k">New entries</span><span class="v ${r.halt_new_entries ? 'neg' : 'pos'}">${r.halt_new_entries ? 'HALTED' : 'ALLOWED'}</span></div>
          <div class="stat-row"><span class="k">Halt reason</span><span class="v" style="font-family:var(--sans);font-weight:500">${esc(r.halt_reason || '—')}</span></div>
          <div class="stat-row"><span class="k">Crypto max exposure</span><span class="v">${r.max_crypto_exposure_pct}%</span></div>
          <div class="stat-row"><span class="k">Options max premium</span><span class="v">${r.max_options_premium_pct}%</span></div>
          <div class="stat-row"><span class="k">Daily loss limit</span><span class="v">${r.daily_loss_limit_pct}%</span></div>
          <div class="stat-row"><span class="k">Max drawdown halt</span><span class="v">${r.max_drawdown_pct}%</span></div>
          <div class="stat-row"><span class="k">Max contracts / position</span><span class="v">${r.max_contracts_per_pos}</span></div>
          <div class="stat-row"><span class="k">Market</span><span class="v ${d.market.open ? 'pos' : 'amber'}" style="font-family:var(--sans)">${esc(d.market.status)}</span></div>
          <div class="stat-row"><span class="k">Clock synced</span><span class="v">${d.market.clock_valid ? 'yes' : 'no'} (${timeAgo(d.market.last_clock_ns || 0)})</span></div>
        </div>
        <div class="divider"></div>
        <div class="hint">Daily loss limit resets on UTC day change. Max drawdown halt latches until equity recovers; risk multiplier is adjusted only by AI Risk Critic within [0.40, 1.50].</div>
      </div>
    </div>

    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">Costs, execution &amp; latency</div><div class="panel-sub">Modeled frictions and hot-path telemetry</div></div></div>
      <div class="panel-body">
        <div class="stat-list" style="margin-top:0">
          <div class="stat-row"><span class="k">Crypto fee / side</span><span class="v">${c.crypto_fee_bps} bps</span></div>
          <div class="stat-row"><span class="k">Crypto slippage / side</span><span class="v">${c.crypto_slippage_bps} bps</span></div>
          <div class="stat-row"><span class="k">Crypto round-trip</span><span class="v">${(c.crypto_roundtrip_bps || 0).toFixed(1)} bps</span></div>
          <div class="stat-row"><span class="k">Option fee / contract / side</span><span class="v">$${c.option_fee_per_contract.toFixed(2)}</span></div>
          <div class="stat-row"><span class="k">Option slippage / contract / side</span><span class="v">$${c.option_slippage_per_contract.toFixed(2)}</span></div>
          <div class="stat-row"><span class="k">Engine hot-path EMA / max</span><span class="v">${fmtLatency(l.engine_ema_us)} / ${fmtLatency(l.engine_max_us)}</span></div>
          <div class="stat-row"><span class="k">Decisions / signals / orders</span><span class="v">${l.decisions} / ${l.signals} / ${l.orders}</span></div>
          <div class="stat-row"><span class="k">Closed trades</span><span class="v">${t.trades} (${t.wins}W / ${t.losses}L)</span></div>
          <div class="stat-row"><span class="k">Total fees</span><span class="v">${fmtUsd(t.fees)}</span></div>
          <div class="stat-row"><span class="k">Options execution</span><span class="v" style="font-family:var(--sans)">${esc(acct.execution || '—')} (${esc(acct.feed || '—')} feed)</span></div>
        </div>
        <div class="divider"></div>
        <div class="hint">Engine latency measures lock wait + in-memory indicator math + strategy/risk decision + order emission. It excludes network transport. Per-feed exchange-to-receiver latency is shown on each asset card; market data timestamps can be batched by the venue.</div>
      </div>
    </div>
  </div>

  <div class="panel mt">
    <div class="panel-head">
      <div><div class="panel-title">Alerts</div><div class="panel-sub">${d.alerts_unack || 0} unread of ${(d.alerts || []).length} stored in memory ring</div></div>
      <button class="btn btn-sm" data-action="ack-all" ${d.alerts_unack ? '' : 'disabled'}>Mark all read</button>
    </div>
    <div>${alertRows}</div>
  </div>

  <div class="panel mt">
    <div class="panel-head"><div><div class="panel-title">Runtime &amp; disclosure</div><div class="panel-sub">Version and environment facts</div></div></div>
    <div class="panel-body">
      <div class="stat-list" style="margin-top:0">
        <div class="stat-row"><span class="k">Engine</span><span class="v">KESTREL ${esc(d.version)}</span></div>
        <div class="stat-row"><span class="k">Mode</span><span class="v">${esc(d.mode)}</span></div>
        <div class="stat-row"><span class="k">Crypto data</span><span class="v" style="font-family:var(--sans)">Kraken Derivatives WS (PF_XBTUSD, PF_ETHUSD, PF_SOLUSD)</span></div>
        <div class="stat-row"><span class="k">Crypto execution</span><span class="v" style="font-family:var(--sans)">In-memory perp paper ledger (no Kraken API keys supplied)</span></div>
        <div class="stat-row"><span class="k">Options data</span><span class="v" style="font-family:var(--sans)">Alpaca ${esc(acct.feed || '')} feed (no OPRA entitlement on supplied key)</span></div>
        <div class="stat-row"><span class="k">Options execution</span><span class="v" style="font-family:var(--sans)">Alpaca paper account (options level 3)</span></div>
        <div class="stat-row"><span class="k">Database</span><span class="v">Postgres @ 127.0.0.1:55432 / open_code_trade</span></div>
        <div class="stat-row"><span class="k">AI model</span><span class="v" style="font-family:var(--sans)">${esc(d.ai.model)} via local OpenCode CLI</span></div>
      </div>
      <div class="divider"></div>
      <div class="hint">Paper/simulated results only. Profitability is the optimization target, never a guarantee; fees, spread, slippage, adverse selection and model error can produce losses. Options quotes use the indicative feed, not OPRA NBBO, and paper fills may differ materially from live fills.</div>
    </div>
  </div>`;
}

/* ------------------------------------------------------------------ */
/* AUTO-TUNE / VALIDATION                                              */
/* ------------------------------------------------------------------ */

function renderTune(d) {
  const t = d.tune || {};
  const pending = !!t.pending;
  const active = !!t.active, passed = !!t.passed;
  let status = 'Idle', badge = 'dim';
  if (pending) { status = 'Waiting for positions to flatten'; badge = 'amber'; }
  else if (active && passed) { status = 'Gate passed'; badge = 'green'; }
  else if (active && (t.adjustments || 0) >= 5) { status = 'Manual intervention'; badge = 'red'; }
  else if (active && (t.trades || 0) >= 20) { status = 'Evaluating'; badge = 'amber'; }
  else if (active) { status = 'Collecting baseline'; badge = 'blue'; }
  else if (passed) { status = 'Passed (monitoring off)'; badge = 'green'; }

  const assetRows = (t.assets || []).map(a => `<tr>
    <td><b>${esc(a.asset)}</b></td>
    <td class="num">${a.trades}</td>
    <td class="num">${a.wins}</td>
    <td class="num ${clsOf(a.net)}">${fmtUsdSigned(a.net)}</td>
    <td class="num">${fmtBps(a.gross_bps)}</td>
    <td class="num">${fmtBps(a.fee_bps)}</td>
    <td class="num ${clsOf(a.net_bps)}">${fmtBps(a.net_bps)}</td>
  </tr>`).join('') || '<tr><td colspan="7"><div class="empty">No baseline trades yet.</div></td></tr>';

  const open = (d.assets || []).some(a => positionValue(a.position));
  return `
  <div class="ai-banner">
    <div>
      <div class="title">Automated conservative validation loop</div>
      <div class="sub">Applies the validation preset, freezes AI auto-tuning, starts a fresh baseline, monitors net-of-cost expectancy, and performs bounded tightening steps (max 5) when the gate fails.</div>
    </div>
    <div class="actions">
      <span class="badge ${badge}">${esc(status)}</span>
    </div>
  </div>

  <div class="grid kpi-grid mt">
    <div class="kpi ${passed ? 'green' : ''}"><div class="kpi-label">Baseline trades</div><div class="kpi-value">${t.trades || 0}</div><div class="kpi-sub">target ≥ 20 before auto-eval</div></div>
    <div class="kpi ${clsOf(t.net)}"><div class="kpi-label">Net P&amp;L</div><div class="kpi-value ${clsOf(t.net)}">${fmtUsdSigned(t.net || 0)}</div><div class="kpi-sub">${t.wins || 0} wins</div></div>
    <div class="kpi"><div class="kpi-label">Net expectancy</div><div class="kpi-value ${clsOf(t.net_bps)}">${fmtBps(t.net_bps || 0)}</div><div class="kpi-sub">per trade, after costs</div></div>
    <div class="kpi"><div class="kpi-label">Gross / fee</div><div class="kpi-value">${fmtBps(t.gross_bps || 0)}</div><div class="kpi-sub">fees ${fmtBps(t.fee_bps || 0)} / trade</div></div>
    <div class="kpi"><div class="kpi-label">Profit factor</div><div class="kpi-value">${isNum(t.profit_factor) ? t.profit_factor.toFixed(2) : '—'}</div><div class="kpi-sub">gate requires &gt; 1.20</div></div>
    <div class="kpi purple"><div class="kpi-label">Auto-tighten steps</div><div class="kpi-value">${t.adjustments || 0} / 5</div><div class="kpi-sub">AI ${t.ai_frozen ? 'frozen' : 'enabled'}</div></div>
  </div>

  <div class="grid two-col mt">
    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">Controls</div><div class="panel-sub">One-click runtime actions — source/build steps are pre-applied</div></div></div>
      <div class="panel-body">
        <div class="keyline" style="flex-wrap:wrap">
          <button class="btn primary" data-action="tune-apply" ${pending ? 'disabled' : ''}>${pending ? 'Preset Queued — Waiting for Flat' : 'Apply Conservative Preset &amp; Start Baseline'}</button>
          <button class="btn" data-action="tune-freeze" ${t.ai_frozen ? 'disabled' : ''}>Freeze AI</button>
          <button class="btn purple" data-action="tune-resume" ${!t.ai_frozen ? 'disabled' : ''}>Resume AI (slow)</button>
          <button class="btn" data-action="tune-stop" ${!active && !pending ? 'disabled' : ''}>${pending ? 'Cancel Queued Apply' : 'Stop Monitoring'}</button>
        </div>
        ${pending
          ? '<div class="hint amber" style="margin-top:8px">New entries are paused while current positions continue normal exit management. The preset and baseline start automatically once all positions are flat.</div>'
          : (open ? '<div class="hint amber" style="margin-top:8px">Open positions detected. Applying now queues the preset, pauses new entries, and waits for current positions to exit normally.</div>' : '')}
        <div class="stat-list" style="margin-top:14px">
          <div class="stat-row"><span class="k">Baseline started</span><span class="v">${t.started_ns ? timeAgo(t.started_ns) : '—'}</span></div>
          <div class="stat-row"><span class="k">Status</span><span class="v">${esc(status)}</span></div>
          <div class="stat-row"><span class="k">AI state</span><span class="v ${t.ai_frozen ? 'amber' : 'pos'}">${t.ai_frozen ? 'FROZEN' : 'ENABLED'}</span></div>
          <div class="stat-row"><span class="k">Risk multiplier</span><span class="v">×${(d.risk && d.risk.multiplier || 0).toFixed(2)}</span></div>
        </div>
        <div class="divider"></div>
        <div class="hint">If positions are open, applying queues the preset, pauses new entries, and lets existing positions exit normally. Once flat, it backs up current policies to <code>policies_backup</code>, resets all five policies to conservative defaults, sets risk multiplier 0.50, freezes AI, and starts the baseline. Auto-tuning evaluates after ≥20 crypto trades and then every ≥15 new trades; failing baselines tighten losing assets by +0.20 cost multiple, +30s cooldown, +15s min hold, up to 5 steps.</div>
      </div>
    </div>
    <div class="panel">
      <div class="panel-head"><div><div class="panel-title">Validation gate</div><div class="panel-sub">All must hold over the baseline window</div></div></div>
      <div class="panel-body">
        <div class="stat-list" style="margin-top:0">
          <div class="stat-row"><span class="k">Net expectancy</span><span class="v ${(t.net_bps || 0) > 0 ? 'pos' : 'neg'}">${fmtBps(t.net_bps || 0)} ${((t.net_bps || 0) > 0) ? '✓' : '✗'} <span class="dim">(need &gt; 0)</span></span></div>
          <div class="stat-row"><span class="k">Gross minus fees</span><span class="v ${((t.gross_bps || 0) - (t.fee_bps || 0)) > 2 ? 'pos' : 'neg'}">${fmtBps((t.gross_bps || 0) - (t.fee_bps || 0))} ${((t.gross_bps || 0) - (t.fee_bps || 0)) > 2 ? '✓' : '✗'} <span class="dim">(need &gt; +2 bps)</span></span></div>
          <div class="stat-row"><span class="k">Profit factor</span><span class="v ${(t.profit_factor || 0) > 1.2 ? 'pos' : 'neg'}">${isNum(t.profit_factor) ? t.profit_factor.toFixed(2) : '—'} ${(t.profit_factor || 0) > 1.2 ? '✓' : '✗'} <span class="dim">(need &gt; 1.20)</span></div>
          <div class="stat-row"><span class="k">Sample size</span><span class="v ${(t.trades || 0) >= 20 ? 'pos' : 'amber'}">${t.trades || 0} crypto trades ${(t.trades || 0) >= 20 ? '✓' : '…'} <span class="dim">(need ≥ 20)</span></span></div>
        </div>
        <div class="divider"></div>
        <div class="hint">Gate pass only unlocks a continuation decision; it does not auto-scale size or guarantee future profit. If auto-tighten reaches 5 steps, monitoring stops and signals that signal/horizon/cost must be revisited manually.</div>
      </div>
    </div>
  </div>

  <div class="panel mt">
    <div class="panel-head"><div><div class="panel-title">Crypto baseline by asset</div><div class="panel-sub">Closed trades since baseline start — gross, fees and net per trade</div></div></div>
    <div class="panel-body flush"><div class="table-wrap"><table class="data">
      <thead><tr><th>Asset</th><th class="num">Trades</th><th class="num">Wins</th><th class="num">Net P&amp;L</th><th class="num">Gross bps</th><th class="num">Fee bps</th><th class="num">Net bps</th></tr></thead>
      <tbody>${assetRows}</tbody>
    </table></div></div>
  </div>

  <div class="panel mt">
    <div class="panel-head"><div><div class="panel-title">What the preset changes</div><div class="panel-sub">Current defaults applied to all five policies</div></div></div>
    <div class="panel-body">
      <div class="table-wrap"><table class="data compact">
        <thead><tr><th>Asset</th><th class="num">Cost mult</th><th class="num">Expected move</th><th class="num">Exit thr</th><th class="num">Max hold</th><th class="num">Cooldown</th><th class="num">Min hold</th><th class="num">Probe window</th></tr></thead>
        <tbody>
          <tr><td><b>BTC</b></td><td class="num">2.00</td><td class="num">35 bps</td><td class="num">0.80</td><td class="num">600s</td><td class="num">150s</td><td class="num">180s</td><td class="num">900s</td></tr>
          <tr><td><b>ETH</b></td><td class="num">2.00</td><td class="num">40 bps</td><td class="num">0.80</td><td class="num">540s</td><td class="num">150s</td><td class="num">160s</td><td class="num">900s</td></tr>
          <tr><td><b>SOL</b></td><td class="num">2.20</td><td class="num">50 bps</td><td class="num">0.80</td><td class="num">420s</td><td class="num">180s</td><td class="num">140s</td><td class="num">900s</td></tr>
          <tr><td><b>SPY/QQQ</b></td><td class="num">1.50</td><td class="num">20/28 bps</td><td class="num">0.26/0.25</td><td class="num">opt hold</td><td class="num">45/40s</td><td class="num">—</td><td class="num">300/270s</td></tr>
        </tbody>
      </table></div>
      <div class="divider"></div>
      <div class="hint">Crypto cost gate now includes live bid/ask spread; entries skip when spread &gt; 5 bps; probe size is 0.25×. Trailing exits are cost-aware and ratchet only after clearing round-trip fees + slippage.</div>
    </div>
  </div>`;
}

/* ------------------------------------------------------------------ */
/* LOTTERY PREDICTION REFERENCE                                        */
/* ------------------------------------------------------------------ */

function lotteryDateLabel(iso) {
  if (!iso) return '—';
  const dt = new Date(iso + 'T12:00:00Z');
  if (isNaN(dt.getTime())) return iso;
  return dt.toLocaleDateString('en-US', { weekday: 'short', month: 'short', day: 'numeric', year: 'numeric', timeZone: 'UTC' });
}

function renderLottery(d) {
  const lot = d.lottery || { disclaimer: '', games: [] };
  const notes = {
    mega_millions: 'GreedyMaxCover4-H spreads 10 tickets across the high field {32–70} to cover as many different 4-number combinations as possible. No two numbers are consecutive and every ticket spans at least 30 numbers. The Mega Ball cycles through the less-popular high half 13–24.',
    powerball: 'A deterministic Kronecker walk through the 69-number and 26-number fields, seeded by the draw date (YYYYMMDD). Filters favour distinct numbers, at least three high numbers, no arithmetic progressions, a balanced sum, a Powerball of 14 or higher, and no duplicate tickets.',
    superlotto_plus: 'A 53-ticket covering wheel built from the high pool 36–47 (excluding round multiples of five). If all five winning main numbers land inside that 10-number pool, the wheel guarantees at least one ticket matches 4 or more main numbers. Mega Numbers cycle through 14–27.',
  };
  const notesShort = {
    mega_millions: 'Coverage-first 10-ticket set: maximize distinct 4-number coverage in the high field, minimize popular-number overlap.',
    powerball: 'Draw-date seeded low-discrepancy spread with high-field and anti-pattern filters.',
    superlotto_plus: '53-ticket wheel-first cover: guarantees a ≥4 match if all 5 winners fall in the 10-number pool.',
  };
  const cards = (lot.games || []).map(g => {
    const cls = g.id === 'mega_millions' ? 'lot-mm' : (g.id === 'powerball' ? 'lot-pb' : 'lot-sl');
    const lines = (g.lines || []).map((l, i) => `<div class="lot-ticket">
      <div class="lot-ticket-head">
        <span class="lot-ticket-label">Ticket ${i + 1}</span>
        ${g.id === 'powerball' ? `<span class="lot-index">index k=${l.index}</span>` : ''}
      </div>
      <div class="lot-balls" aria-label="Ticket ${i + 1}">
        ${(l.mains || []).map(n => `<span class="lot-ball">${n}</span>`).join('')}
        <span class="lot-plus">+</span>
        <span class="lot-ball lot-special" title="${esc(g.special_name)}">${l.special}</span>
        <span class="lot-special-label">${esc(g.special_name)}</span>
      </div>
    </div>`).join('');
    const setOdds = g.outcomes > 0 && g.n_lines > 0 ? g.outcomes / g.n_lines : 0;
    return `<div class="panel mt lot-game ${cls}">
      <div class="lot-game-head">
        <div>
          <div class="lot-game-name">${esc(g.name)}</div>
          <div class="lot-game-algo">${esc(g.algorithm)}</div>
        </div>
        <div class="lot-draw-pill">
          <span>Next draw: ${esc(lotteryDateLabel(g.draw_date))}</span>
          <span class="sub">${esc(g.draw_days)}</span>
        </div>
      </div>
      <div class="panel-body">
        <div class="lot-facts">
          <div class="lot-fact">
            <div class="lot-fact-label">How to play this game</div>
            <div class="lot-fact-value">Pick 5 numbers ${g.main_min}–${g.main_max} + 1 ${esc(g.special_name)} ${g.special_min}–${g.special_max}</div>
          </div>
          <div class="lot-fact">
            <div class="lot-fact-label">Your set</div>
            <div class="lot-fact-value">${g.n_lines} tickets · ${fmtUsd(g.total_cost)} total</div>
            <div class="lot-fact-sub">${fmtUsd(g.ticket_cost)} per ticket</div>
          </div>
          <div class="lot-fact">
            <div class="lot-fact-label">Chance per single ticket</div>
            <div class="lot-fact-value mono">1 in ${Number(g.outcomes).toLocaleString('en-US')}</div>
            <div class="lot-fact-sub">Same as every other valid ticket</div>
          </div>
          <div class="lot-fact">
            <div class="lot-fact-label">Chance any of your ${g.n_lines} tickets wins jackpot</div>
            <div class="lot-fact-value mono">1 in ${Math.round(setOdds).toLocaleString('en-US')}</div>
            <div class="lot-fact-sub">${g.n_lines} distinct tickets ÷ ${Number(g.outcomes).toLocaleString('en-US')} outcomes</div>
          </div>
        </div>

        <div class="section-head" style="margin-top:0;margin-bottom:8px">
          <div>
            <div class="section-title" style="font-size:13px">Your numbers — ${esc(g.name)}</div>
            <div class="section-sub">${esc(notesShort[g.id] || '')}</div>
          </div>
        </div>
        <div class="lot-ticket-grid">${lines || '<div class="empty">No tickets generated</div>'}</div>

        <details class="lot-details">
          <summary>How these numbers were chosen &amp; what it means</summary>
          <p>${esc(notes[g.id] || '')}</p>
          <p><b>Break-even jackpot (no split):</b> ${fmtUsd(g.break_even_jackpot)}. At a jackpot below this level, the ticket's own expected value is below its price even before taxes and sharing.</p>
          <p><b>Important:</b> this construction does not predict the draw and does not increase the chance of winning. Any other valid set of ${g.n_lines} distinct tickets has the exact same jackpot odds.</p>
        </details>
      </div>
    </div>`;
  }).join('');

  return `
  <div class="lot-hero">
    <div>
      <div class="lot-hero-title">Lottery reference picks</div>
      <div class="lot-hero-sub">Easy-to-read number sets for the next scheduled California draws: Mega Millions, Powerball and SuperLotto Plus. Each set is generated by a deterministic mathematical construction described below — not by predicting future draws.</div>
    </div>
    <span class="badge amber" style="flex-shrink:0">1/N for every ticket</span>
  </div>

  ${cards}

  <div class="panel mt">
    <div class="panel-head"><div><div class="panel-title">Read this first</div><div class="panel-sub">Plain-language explanation of what these sets can and cannot do</div></div></div>
    <div class="panel-body">
      <div class="lot-explain-grid">
        <div class="lot-explain">
          <div class="lot-explain-title">Every combination has the same chance</div>
          <div class="lot-explain-body">Lottery draws are independent and uniform. Picking "hot", "cold", "lucky", or algorithm-generated numbers cannot raise the jackpot probability above <b>1 in N</b> per ticket. The wheels and sequences only change how tickets are arranged relative to each other.</div>
        </div>
        <div class="lot-explain">
          <div class="lot-explain-title">What these algorithms actually optimize</div>
          <div class="lot-explain-body">Coverage of 4-number combinations, spread across the number field, avoiding popular birthday/pattern clusters (jackpot-sharing exposure), and structural constraints. They are useful as systematic ways to <b>spend a fixed budget</b>, not as an edge.</div>
        </div>
        <div class="lot-explain">
          <div class="lot-explain-title">What is not guaranteed</div>
          <div class="lot-explain-body">No prize, no profit, no improved odds. Even the SuperLotto covering guarantee only activates if all five winning mains fall inside its 10-number pool (about 1 in 6,087 draws), and it guarantees a ≥4-match ticket, not a jackpot.</div>
        </div>
      </div>
      <div class="divider"></div>
      <div class="hint" style="line-height:1.55">${esc(lot.disclaimer || '')}</div>
      <div class="hint" style="margin-top:6px">Play responsibly. Lottery tickets are entertainment with negative expected value at normal jackpot levels; only spend what you can afford to lose.</div>
    </div>
  </div>`;
}

/* ------------------------------------------------------------------ */
/* canvas charts                                                       */
/* ------------------------------------------------------------------ */

function setupCanvas(canvas) {
  const dpr = window.devicePixelRatio || 1;
  const w = Math.max(10, canvas.clientWidth || canvas.parentElement.clientWidth || 300);
  const h = Math.max(10, canvas.clientHeight || 200);
  canvas.width = Math.round(w * dpr);
  canvas.height = Math.round(h * dpr);
  const ctx = canvas.getContext('2d');
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  return { ctx, w, h };
}

function seriesPct(d, key) {
  const curve = d.equity_curve || [];
  if (!curve.length) return [];
  const init = key === 'crypto' ? d.crypto.initial : (key === 'options' ? d.options.initial : (d.totals.initial_equity || 1));
  return curve.map(pt => init > 0 ? (pt[key] - init) / init * 100 : 0);
}

function drawEquityChart(d) {
  const canvas = $('#equity-canvas');
  if (!canvas) return;
  const curve = d.equity_curve || [];
  if (curve.length < 2) return;
  const { ctx, w, h } = setupCanvas(canvas);
  const series = [
    { key: 'total', color: '#38bdf8', data: seriesPct(d, 'total'), width: 2.4, fill: true },
    { key: 'crypto', color: '#fbbf24', data: seriesPct(d, 'crypto'), width: 1.5, fill: false },
    { key: 'options', color: '#c084fc', data: seriesPct(d, 'options'), width: 1.5, fill: false },
  ];
  let mn = Infinity, mx = -Infinity;
  for (const s of series) for (const v of s.data) { if (v < mn) mn = v; if (v > mx) mx = v; }
  if (!isFinite(mn) || !isFinite(mx)) return;
  if (mx - mn < 0.01) { const mid = (mx + mn) / 2; mn = mid - 0.02; mx = mid + 0.02; }
  const pad = (mx - mn) * 0.14;
  mn -= pad; mx += pad;
  if (mn > 0) mn = 0;
  const leftPad = 10, rightPad = 62, topPad = 14, bottomPad = 26;
  const plotW = w - leftPad - rightPad;
  const plotH = h - topPad - bottomPad;
  const xAt = i => leftPad + (curve.length <= 1 ? plotW / 2 : i / (curve.length - 1) * plotW);
  const yAt = v => topPad + (mx - v) / (mx - mn) * plotH;

  ctx.clearRect(0, 0, w, h);

  // grid + axis labels
  ctx.font = '10px ui-monospace, Menlo, monospace';
  ctx.textBaseline = 'middle';
  const ticks = 5;
  for (let i = 0; i <= ticks; i++) {
    const val = mx - (mx - mn) * i / ticks;
    const y = Math.round(yAt(val)) + 0.5;
    ctx.strokeStyle = Math.abs(val) < 1e-9 ? 'rgba(148,163,184,0.35)' : 'rgba(30,43,64,0.75)';
    ctx.lineWidth = 1;
    ctx.beginPath(); ctx.moveTo(leftPad, y); ctx.lineTo(leftPad + plotW, y); ctx.stroke();
    ctx.fillStyle = 'rgba(159,176,200,0.85)';
    ctx.textAlign = 'left';
    ctx.fillText((val >= 0 ? '+' : '') + val.toFixed(3) + '%', leftPad + plotW + 8, y);
  }

  // x labels
  const xTicks = Math.min(4, curve.length);
  ctx.textAlign = 'center';
  ctx.textBaseline = 'top';
  ctx.fillStyle = 'rgba(107,127,156,0.95)';
  for (let i = 0; i < xTicks; i++) {
    const idx = Math.round(i / Math.max(1, xTicks - 1) * (curve.length - 1));
    const label = fmtTime(curve[idx].ts_iso);
    const x = xAt(idx);
    ctx.textAlign = i === 0 ? 'left' : (i === xTicks - 1 ? 'right' : 'center');
    ctx.fillText(label, x, topPad + plotH + 8);
  }

  // total area fill
  const total = series[0];
  if (total.data.length > 1) {
    const zeroY = Math.max(topPad, Math.min(topPad + plotH, yAt(0)));
    const grad = ctx.createLinearGradient(0, topPad, 0, topPad + plotH);
    grad.addColorStop(0, 'rgba(56,189,248,0.20)');
    grad.addColorStop(1, 'rgba(56,189,248,0.01)');
    ctx.beginPath();
    total.data.forEach((v, i) => { const x = xAt(i), y = yAt(v); if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y); });
    ctx.lineTo(xAt(total.data.length - 1), zeroY);
    ctx.lineTo(xAt(0), zeroY);
    ctx.closePath();
    ctx.fillStyle = grad;
    ctx.fill();
  }

  // lines
  for (const s of series) {
    if (s.data.length < 2) continue;
    ctx.beginPath();
    s.data.forEach((v, i) => { const x = xAt(i), y = yAt(v); if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y); });
    ctx.strokeStyle = s.color;
    ctx.lineWidth = s.width;
    ctx.lineJoin = 'round';
    ctx.lineCap = 'round';
    ctx.stroke();
    // last point dot
    const lx = xAt(s.data.length - 1), ly = yAt(s.data[s.data.length - 1]);
    ctx.beginPath(); ctx.arc(lx, ly, s.key === 'total' ? 3.6 : 2.4, 0, Math.PI * 2);
    ctx.fillStyle = s.color; ctx.fill();
  }
}

function drawSparklines() {
  for (const canvas of $$('canvas[data-spark]')) {
    const sym = canvas.dataset.spark;
    const color = canvas.dataset.color || '#38bdf8';
    const data = state.priceHistory[sym] || [];
    const { ctx, w, h } = setupCanvas(canvas);
    ctx.clearRect(0, 0, w, h);
    if (data.length < 2) {
      ctx.fillStyle = 'rgba(107,127,156,0.8)';
      ctx.font = '10px sans-serif';
      ctx.textAlign = 'center';
      ctx.textBaseline = 'middle';
      ctx.fillText('price history accumulating…', w / 2, h / 2);
      continue;
    }
    let mn = Math.min(...data), mx = Math.max(...data);
    if (mx - mn < 1e-9) { mn -= 1; mx += 1; }
    const pad = (mx - mn) * 0.12;
    mn -= pad; mx += pad;
    const xAt = i => 2 + i / (data.length - 1) * (w - 4);
    const yAt = v => 3 + (mx - v) / (mx - mn) * (h - 6);
    const grad = ctx.createLinearGradient(0, 0, 0, h);
    grad.addColorStop(0, color + '33');
    grad.addColorStop(1, color + '00');
    ctx.beginPath();
    data.forEach((v, i) => { const x = xAt(i), y = yAt(v); if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y); });
    ctx.lineTo(xAt(data.length - 1), h); ctx.lineTo(xAt(0), h); ctx.closePath();
    ctx.fillStyle = grad; ctx.fill();
    ctx.beginPath();
    data.forEach((v, i) => { const x = xAt(i), y = yAt(v); if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y); });
    ctx.strokeStyle = color; ctx.lineWidth = 1.6; ctx.lineJoin = 'round'; ctx.stroke();
  }
}

/* ------------------------------------------------------------------ */
/* actions                                                             */
/* ------------------------------------------------------------------ */

function toast(message, isError = false) {
  const wrap = $('#toast-wrap');
  const el = document.createElement('div');
  el.className = 'toast' + (isError ? ' error' : '');
  el.textContent = message;
  wrap.appendChild(el);
  setTimeout(() => { el.remove(); }, 3800);
}

async function triggerAI(kind) {
  const url = kind === 'risk' ? '/api/ai/risk' : '/api/ai/reflect';
  try {
    const res = await fetchJson(url, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{}' });
    toast(`Queued ${kind === 'risk' ? 'Risk Critic' : 'Strategist'} review${res && res.agent ? ' (' + res.agent + ')' : ''}`);
    setTimeout(poll, 400);
  } catch (err) {
    toast('AI request failed: ' + (err.message || 'unknown error'), true);
  }
}

async function tuneAction(action) {
  const urls = {
    'tune-apply': '/api/tune/apply',
    'tune-freeze': '/api/tune/freeze',
    'tune-resume': '/api/tune/resume',
    'tune-stop': '/api/tune/stop',
  };
  const labels = {
    'tune-apply': 'Conservative preset applied; baseline started',
    'tune-freeze': 'AI auto-tuning frozen',
    'tune-resume': 'AI auto-tuning resumed at slow intervals',
    'tune-stop': 'Auto-tune monitoring stopped',
  };
  const url = urls[action];
  if (!url) return;
  try {
    const res = await fetchJson(url, { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{}' });
    if (res && res.ok === false) throw new Error(res.error || 'action failed');
    toast(action === 'tune-apply' && res && res.pending
      ? 'Preset queued; new entries paused until positions exit'
      : (labels[action] || 'Done'));
    setTimeout(poll, 300);
  } catch (err) {
    toast('Auto-tune action failed: ' + (err.message || 'unknown error'), true);
  }
}

async function ackAll() {
  try {
    await fetchJson('/api/alerts/ack', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: '{}' });
    toast('All alerts marked read');
    poll();
  } catch (err) {
    toast('Could not acknowledge alerts: ' + (err.message || 'error'), true);
  }
}

function setTab(tab, updateHash = true) {
  if (!TABS.includes(tab)) tab = 'overview';
  state.activeTab = tab;
  $$('.tab').forEach(b => b.classList.toggle('active', b.dataset.tab === tab));
  if (updateHash && location.hash !== '#' + tab) {
    try { history.replaceState(null, '', '#' + tab); } catch (_) { location.hash = tab; }
  }
  if (state.data) renderView(state.data);
}

document.addEventListener('click', ev => {
  const tabBtn = ev.target.closest('.tab[data-tab]');
  if (tabBtn) { setTab(tabBtn.dataset.tab); return; }

  const gotoEl = ev.target.closest('[data-goto]');
  if (gotoEl) { setTab(gotoEl.dataset.goto); window.scrollTo({ top: 0, behavior: 'smooth' }); return; }

  const actionEl = ev.target.closest('[data-action]');
  if (actionEl) {
    const act = actionEl.dataset.action;
    if (act === 'trigger-ai') { triggerAI(actionEl.dataset.kind || 'strat'); return; }
    if (act.indexOf('tune-') === 0) { tuneAction(act); return; }
    if (act === 'trade-filter') { state.tradeFilter = actionEl.dataset.filter || 'all'; if (state.data) renderView(state.data); return; }
    if (act === 'ack-all') { ackAll(); return; }
    if (act === 'open-alerts') { openDrawer(); return; }
  }

  if (ev.target.closest('#bell-btn')) { openDrawer(); return; }
  if (ev.target.closest('#drawer-close') || ev.target.closest('#drawer-backdrop')) { closeDrawer(); return; }
  if (ev.target.closest('#ack-all-btn')) { ackAll(); return; }
});

document.addEventListener('keydown', ev => {
  if (ev.key === 'Escape' && state.drawerOpen) closeDrawer();
});

window.addEventListener('resize', () => {
  if (state.data && state.activeTab === 'overview') drawEquityChart(state.data);
  if (state.data && state.activeTab === 'crypto') drawSparklines();
});

window.addEventListener('hashchange', () => {
  const tab = hashTab();
  if (tab !== state.activeTab) setTab(tab, false);
  window.scrollTo({ top: 0 });
});

/* ------------------------------------------------------------------ */
/* boot                                                                */
/* ------------------------------------------------------------------ */

(async function boot() {
  setTab(state.activeTab, false);
  await poll();
  pollHealth();
  setInterval(poll, 1500);
  setInterval(pollHealth, 15000);
})();
