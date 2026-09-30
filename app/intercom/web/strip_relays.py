# -*- coding: utf-8 -*-
"""从 web/index.html 一键删除 S1E 物理继电器(relay_1/2/3)全部 UI/JS,
并顺带修复 HA token 回传(loadHaConfig 回填 token 输入框)。
锚定+assert 手术,建立在本仓库既有模式上(make_s1e_intercom.py)。
"""
import io, sys

p = r"D:\200-Person\leelen_intercom_opensrc\app\intercom\web\index.html"
s = io.open(p, encoding="utf-8").read()
orig = s

def sub(old, new, n=1):
    global s
    c = s.count(old)
    assert c >= n and (c <= n), "anchor x%d != %d:\n%r" % (c, n, old[:160])
    s = s.replace(old, new, n)
    return c

# ---------- CSS ----------
sub(u'''    /* Switch Relays */
    .relays-list { display: grid; grid-template-columns: repeat(3, 1fr); gap: 12px; }
    .relay-item { background: rgba(15, 23, 42, 0.6); border: 1px solid var(--border-card); border-radius: var(--radius-md); padding: 14px; text-align: center; cursor: pointer; transition: all 0.2s; position: relative; }
    .relay-item:hover { border-color: var(--border-accent); }
    .relay-item.on { background: rgba(14, 165, 233, 0.15); border-color: var(--accent-cyan); box-shadow: 0 0 12px rgba(56, 189, 248, 0.2); }
    .relay-icon { font-size: 26px; margin-bottom: 6px; }
    .relay-name { font-size: 14px; font-weight: 600; }
    .relay-status { font-size: 12px; color: var(--text-muted); margin-top: 4px; }
    .relay-item.on .relay-status { color: #38bdf8; font-weight: 500; }
''', '')

sub(u'''    #prev-clock, #prev-weather, #prev-relays { max-width: 100%; max-height: 100%; min-width: 0; min-height: 0; overflow: hidden; box-sizing: border-box; }
    #prev-relays { gap: 4px; padding: 4px !important; }
    #prev-relays > div { min-width: 0; min-height: 0; margin: 0 2px !important; overflow: hidden; }
''', u'''    #prev-clock, #prev-weather { max-width: 100%; max-height: 100%; min-width: 0; min-height: 0; overflow: hidden; box-sizing: border-box; }
''')

sub(u'''      .relays-list { grid-template-columns: 1fr !important; }
''', '')

# ---------- palette ----------
sub(u'''            <div class="palette-item" draggable="true" ondragstart="onPaletteDragStart(event, 'relay_1')" onclick="onPaletteClickAdd('relay_1')">🔌 开关 1</div>
            <div class="palette-item" draggable="true" ondragstart="onPaletteDragStart(event, 'relay_2')" onclick="onPaletteClickAdd('relay_2')">🔌 开关 2</div>
            <div class="palette-item" draggable="true" ondragstart="onPaletteDragStart(event, 'relay_3')" onclick="onPaletteClickAdd('relay_3')">🔌 开关 3</div>
''', '')

# ---------- domain select option + relay bind group ----------
sub(u'''                      <option value="relay">relay 物理继电器</option>
''', '')

sub(u'''                  <div class="form-group" id="entityRelayGroup" style="display:none;">
                    <label class="form-label">绑定物理继电器 (relay 1/2/3)</label>
                    <div style="display:flex;gap:8px;">
                      <button type="button" class="btn-secondary relay-idx-btn" data-relay-idx="1" style="flex:1;padding:9px 0;text-align:center;" onclick="setEntityRelayIdx(1)">继电器 1</button>
                      <button type="button" class="btn-secondary relay-idx-btn" data-relay-idx="2" style="flex:1;padding:9px 0;text-align:center;" onclick="setEntityRelayIdx(2)">继电器 2</button>
                      <button type="button" class="btn-secondary relay-idx-btn" data-relay-idx="3" style="flex:1;padding:9px 0;text-align:center;" onclick="setEntityRelayIdx(3)">继电器 3</button>
                    </div>
                    <div style="font-size:11px;color:#64748b;margin-top:6px;">显示名称/图标留空时回退为该继电器的已配置名称/图标</div>
                  </div>
''', '')

sub(u'''              <div class="form-group" id="relaysOrderGroup" style="display:none;">
                <label class="form-label" style="display:flex; justify-content:space-between; align-items:center; margin-bottom:8px;">
                  <span>🔀 3 路开关拖拽调序 (按住拖动或点击调换)</span>
                  <span style="font-size:11px; color:var(--accent-cyan);" id="orderIndicator">1 → 2 → 3</span>
                </label>
                <div id="sortableRelaysList" style="display:flex; flex-direction:column; gap:8px;"></div>
              </div>
''', '')

# ---------- default layout ----------
sub(u'''            { id: 'c1', type: 'clock', style: 'digital_minimal', enabled: true, col: 0, row: 0, w: 2, h: 1 },
            { id: 'c2', type: 'weather', style: 'stock_illustrated', enabled: true, col: 2, row: 0, w: 1, h: 1 },
            { id: 'c3', type: 'relays', style: 'grid_tiles', enabled: true, col: 0, row: 1, w: 3, h: 2, order: [1, 2, 3] }
''', u'''            { id: 'c1', type: 'clock', style: 'digital_minimal', enabled: true, col: 0, row: 0, w: 2, h: 1 },
            { id: 'c2', type: 'weather', style: 'stock_illustrated', enabled: true, col: 2, row: 0, w: 1, h: 1 }
''')

# ---------- globals + stub ----------
sub(u'''    let g_relayNames = { 1: "射灯", 2: "餐厅灯", 3: "厨房灯" };
    let g_relayIcons = { 1: "spotlight_a", 2: "chandelier_c", 3: "ceiling_light" };
    let g_relayStates = { 1: false, 2: false, 3: false };
    let g_relayOrder = [1, 2, 3];
    let _switchConfigLoaded = false;

    function renderOverviewRelays() {} // 控制卡已裁剪: 保留空实现,applyLayoutToUI/编辑器仍调用
''', '')

# ---------- defaultStyleFor ----------
sub(u'''      if (type === 'relays') return 'grid_tiles';
''', '')

# ---------- newComp ----------
sub(u'''      else if (type === 'relay_1' || type === 'relay_2' || type === 'relay_3') {
        comp.type = 'entity';
        comp.domain = 'relay';
        comp.relay_idx = Number(type.split('_')[1]) || 1;
        comp.entity_id = '';
        comp.name = '';
        comp.icon = '';
        comp.w = 1;
        comp.h = 2;
        comp.options = { show_actions: 0, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] };
      }
      else if (type === 'relays') { comp.order = [1, 2, 3]; }
      else if (type === 'entity') {
        comp.entity_id = '';
        comp.domain = 'light';
        comp.relay_idx = 1;
''', u'''      else if (type === 'entity') {
        comp.entity_id = '';
        comp.domain = 'light';
''')

# ---------- normalizeRelayOrder ----------
sub(u'''    function normalizeRelayOrder(order) {
      const arr = Array.isArray(order) ? order.map(Number) : [];
      const result = [1, 2, 3].filter(v => arr.indexOf(v) >= 0);
      [1, 2, 3].forEach(v => { if (result.indexOf(v) < 0) result.push(v); });
      return result.slice(0, 3);
    }
''', '')

# ---------- renderOverviewRelays call sites (exact 6-space line only; the 10-space
# one inside saveLayoutP0 is removed by the saveLayoutP0 block replacement below) ----------
import re as _re
_s2, _n = _re.subn(r'^ {6}renderOverviewRelays\(\);\r?$', '', s, flags=_re.M)   # CRLF-normalized handle
assert _n == 8, "renderOverviewRelays 6sp calls = %d" % _n
s = _s2

# ---------- placeComponentAt ----------
sub(u'''      const m = layoutGridMetrics(screen);
      const isRelayType = (type === 'relay_1' || type === 'relay_2' || type === 'relay_3');
      const w = (type === 'clock') ? 2 : 1;
      let h = isRelayType ? Math.min(2, m.rows) : 1;
''', u'''      const m = layoutGridMetrics(screen);
      const w = (type === 'clock') ? 2 : 1;
      let h = 1;
''')

# ---------- deleteComponent label ----------
sub(u'''      const label = (comp.type === 'entity') ? (comp.domain === 'relay' ? ('开关 ' + (comp.relay_idx || 1)) : (comp.name || comp.entity_id || '实体组件')) : (comp.type === 'feature' ? (comp.name || '功能入口') : ({ clock: '时钟', weather: '天气', relays: '3路开关' }[comp.type] || comp.type));
''', u'''      const label = (comp.type === 'entity') ? (comp.name || comp.entity_id || '实体组件') : (comp.type === 'feature' ? (comp.name || '功能入口') : ({ clock: '时钟', weather: '天气' }[comp.type] || comp.type));
''')

# ---------- compPreviewHtml ----------
sub(u'''      const labels = { clock: '🕒 时钟', weather: '⛅ 天气', relays: '🔌 3路开关', entity: '🧩 实体', feature: '🔘 功能' };
''', u'''      const labels = { clock: '🕒 时钟', weather: '⛅ 天气', entity: '🧩 实体', feature: '🔘 功能' };
''')

sub(u'''        if (c.domain === 'relay') {
          const idx = Math.min(3, Math.max(1, Number(c.relay_idx) || 1));
          name = c.name || g_relayNames[idx] || ('开关' + idx);
          icon = c.icon || aqaraToKey(g_relayIcons[idx] || 'spotlight_a');
          const badgeRelay = '<span class="comp-badge">🔌 开关 ' + idx + '</span>';
          return badgeRelay +
            '<div style="pointer-events:none;display:flex;flex-direction:column;align-items:center;justify-content:center;height:100%;padding:4px;">' +
            '  <div style="width:36px;height:36px;border-radius:50%;background:#222e42;border:1px solid #2d3e58;display:flex;align-items:center;justify-content:center;margin-bottom:6px;">' +
            '    <span style="font-size:16px;">' + esc(icon) + '</span>' +
            '  </div>' +
            '  <div style="font-size:13px;font-weight:500;color:#f8fafc;text-align:center;word-break:break-all;line-height:1.2;">' + esc(name) + '</div>' +
            '</div>';
        }
''', '')

# ---------- inspector title + style select + group visibility ----------
sub(u'''      if (comp.type === 'entity' && comp.domain === 'relay') {
        if (title) title.innerText = '🛠️ 属性: 开关 ' + (comp.relay_idx || 1) + ' (' + comp.id + ')';
      } else {
        if (title) title.innerText = '🛠️ 属性: ' + comp.type.toUpperCase() + ' (' + comp.id + ')';
      }
''', u'''      if (title) title.innerText = '🛠️ 属性: ' + comp.type.toUpperCase() + ' (' + comp.id + ')';
''')

sub(u'''      } else if (comp.type === 'relays') {
        selStyle.innerHTML = '<option value="grid_tiles">横向 3 宫格插画磁贴 (3-Tile Cards)</option><option value="card_rows">竖排卡片行 (Card Rows)</option>';
''', '')

sub(u'''      const entGrp = document.getElementById('entityGroup');
      const relGrp = document.getElementById('relaysOrderGroup');
      const featGrp = document.getElementById('featureGroup');
      if (entGrp) entGrp.style.display = (comp.type === 'entity') ? 'block' : 'none';
      if (relGrp) relGrp.style.display = (comp.type === 'relays') ? 'block' : 'none';
      if (featGrp) featGrp.style.display = (comp.type === 'feature') ? 'block' : 'none';
      if (comp.type === 'entity') fillEntityForm(comp);
      if (comp.type === 'relays') renderSortableRelaysList();
      if (comp.type === 'feature') fillFeatureForm(comp);
''', u'''      const entGrp = document.getElementById('entityGroup');
      const featGrp = document.getElementById('featureGroup');
      if (entGrp) entGrp.style.display = (comp.type === 'entity') ? 'block' : 'none';
      if (featGrp) featGrp.style.display = (comp.type === 'feature') ? 'block' : 'none';
      if (comp.type === 'entity') fillEntityForm(comp);
      if (comp.type === 'feature') fillFeatureForm(comp);
''')

# ---------- fillEntityForm tail ----------
sub(u'''      if (stateBorder) stateBorder.checked = !!opts.state_border;
      syncRelayIdxButtons(comp.relay_idx || 1);
      syncEntitySubVisibility();
    }
''', u'''      if (stateBorder) stateBorder.checked = !!opts.state_border;
    }
''')

# ---------- relay functions ----------
sub(u'''    function syncEntitySubVisibility() {
      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;
      const isRelay = !!(comp && comp.type === 'entity' && comp.domain === 'relay');
      // relay binds to a physical channel: hide the HA entity binding row, show the 1/2/3 picker
      const bindGrp = document.getElementById('entityBindGroup');
      const relayGrp = document.getElementById('entityRelayGroup');
      if (bindGrp) bindGrp.style.display = isRelay ? 'none' : '';
      if (relayGrp) relayGrp.style.display = isRelay ? 'block' : 'none';
      // relay has no HA detail modal / no inline actions: direct toggle only
      document.querySelectorAll('input[name="entityActionMode"]').forEach(r => {
        r.disabled = isRelay;
        if (isRelay && Number(r.value) !== 0) r.checked = false;
        if (isRelay && Number(r.value) === 0) r.checked = true;
      });
      const showActs = document.getElementById('entityShowActions');
      if (showActs) showActs.disabled = isRelay;
    }

    function syncRelayIdxButtons(idx) {
      const sel = Math.min(3, Math.max(1, Number(idx) || 1));
      document.querySelectorAll('#entityRelayGroup .relay-idx-btn').forEach(b => {
        const active = Number(b.getAttribute('data-relay-idx')) === sel;
        b.style.background = active ? '#2563eb' : '';
        b.style.color = active ? '#ffffff' : '';
      });
    }

    function setEntityRelayIdx(n) {
      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;
      if (!comp || comp.type !== 'entity') return;
      comp.relay_idx = Math.min(3, Math.max(1, Number(n) || 1));
      syncRelayIdxButtons(comp.relay_idx);
      renderEditorCanvas();
      renderScreenTabs();
    }
''', '')

# ---------- onEntityFieldChange ----------
sub(u'''      if (!comp.options) comp.options = {};
      comp.relay_idx = (comp.relay_idx >= 1 && comp.relay_idx <= 3) ? comp.relay_idx : 1;
      if (comp.domain === 'relay') {
        // relay binds to a physical channel, not an HA entity — no entity_id, direct toggle only
        comp.entity_id = '';
        comp.options.action_mode = 0;
      }
      // relay is direct-toggle only: never read the (possibly stale) DOM radio back in
      const amInput = (comp.domain === 'relay') ? null : document.querySelector('input[name="entityActionMode"]:checked');
''', u'''      if (!comp.options) comp.options = {};
      const amInput = document.querySelector('input[name="entityActionMode"]:checked');
''')

# ---------- relays order drag section ----------
sub(u'''    // ---- Relays order (drag sort) ----
    function selectedRelaysComp() {
      const comp = g_selectedComp ? findCompById(g_selectedComp) : null;
      return (comp && comp.type === 'relays') ? comp : null;
    }

    function renderSortableRelaysList() {
      const comp = selectedRelaysComp();
      const order = comp ? normalizeRelayOrder(comp.order) : [1, 2, 3];
      const names = g_relayNames;
      const icons = { 1: '💡', 2: '🏮', 3: '🛋️' };
      const container = document.getElementById('sortableRelaysList');
      if (!container) return;
      const ind = document.getElementById('orderIndicator');
      if (ind) ind.innerText = order.map(ch => names[ch] || ('通道' + ch)).join(' → ');
      container.innerHTML = order.map((ch, idx) => `
        <div class="sortable-item" draggable="true" data-idx="${idx}" data-ch="${ch}"
             ondragstart="onRelayDragStart(event, ${idx})"
             ondragover="onRelayDragOver(event, ${idx})"
             ondragleave="onRelayDragLeave(event)"
             ondrop="onRelayDrop(event, ${idx})"
             ondragend="onRelayDragEnd(event)"
             style="background:rgba(15,23,42,0.85); border:1px solid rgba(255,255,255,0.12); border-radius:8px; padding:10px 12px; display:flex; align-items:center; justify-content:space-between; cursor:grab; user-select:none; transition:all 0.2s; box-shadow:0 2px 8px rgba(0,0,0,0.3);">
          <div style="display:flex; align-items:center; gap:10px;">
            <span style="color:#94a3b8; font-size:16px; cursor:grab;">⠿</span>
            <span style="font-size:11px; background:rgba(56,189,248,0.15); color:#38bdf8; padding:2px 6px; border-radius:4px; font-weight:600;">第 ${idx + 1} 位</span>
            <span style="font-size:13px; font-weight:600; color:#f8fafc;">${icons[ch] || '💡'} ${names[ch] || ('通道 ' + ch)}</span>
          </div>
          <div style="display:flex; gap:4px;">
            <button class="btn-secondary" style="padding:2px 8px; font-size:11px;" onclick="moveRelayOrder(${idx}, -1)" ${idx === 0 ? 'disabled' : ''}>▲ 上移</button>
            <button class="btn-secondary" style="padding:2px 8px; font-size:11px;" onclick="moveRelayOrder(${idx}, 1)" ${idx === order.length - 1 ? 'disabled' : ''}>▼ 下移</button>
          </div>
        </div>
      `).join('');
    }

    let draggedRelayIdx = null;

    function onRelayDragStart(e, idx) {
      draggedRelayIdx = idx;
      e.dataTransfer.effectAllowed = 'move';
      e.target.style.opacity = '0.4';
    }

    function onRelayDragOver(e, idx) {
      e.preventDefault();
      e.dataTransfer.dropEffect = 'move';
      const item = e.currentTarget;
      item.style.borderColor = '#38bdf8';
      item.style.boxShadow = '0 0 12px rgba(56,189,248,0.4)';
    }

    function onRelayDragLeave(e) {
      const item = e.currentTarget;
      item.style.borderColor = 'rgba(255,255,255,0.12)';
      item.style.boxShadow = 'none';
    }

    function onRelayDrop(e, targetIdx) {
      e.preventDefault();
      const item = e.currentTarget;
      item.style.borderColor = 'rgba(255,255,255,0.12)';
      item.style.boxShadow = 'none';
      const comp = selectedRelaysComp();
      if (!comp) return;
      if (draggedRelayIdx !== null && draggedRelayIdx !== targetIdx) {
        const order = normalizeRelayOrder(comp.order);
        const movedItem = order.splice(draggedRelayIdx, 1)[0];
        order.splice(targetIdx, 0, movedItem);
        comp.order = order;
        renderSortableRelaysList();
        renderEditorCanvas();
        showToast('🔀 开关顺序已调换为: ' + order.join(' → '));
      }
    }

    function onRelayDragEnd(e) {
      draggedRelayIdx = null;
      document.querySelectorAll('.sortable-item').forEach(item => {
        item.style.opacity = '1';
        item.style.borderColor = 'rgba(255,255,255,0.12)';
        item.style.boxShadow = 'none';
      });
    }

    function moveRelayOrder(idx, dir) {
      const comp = selectedRelaysComp();
      if (!comp) return;
      const order = normalizeRelayOrder(comp.order);
      const targetIdx = idx + dir;
      if (targetIdx < 0 || targetIdx >= order.length) return;
      const temp = order[idx];
      order[idx] = order[targetIdx];
      order[targetIdx] = temp;
      comp.order = order;
      renderSortableRelaysList();
      renderEditorCanvas();
      showToast('🔀 开关顺序已调换为: ' + order.join(' → '));
    }

''', '')

# ---------- placePresetComp ----------
sub(u'''    function placePresetComp(screen, type, style, w, h, order, extra) {
''', u'''    function placePresetComp(screen, type, style, w, h, extra) {
''')
sub(u'''            const comp = { id: genCompId(), type: type, style: style, enabled: true, col: c, row: r, w: w, h: h };
            if (type === 'relays') comp.order = order || [1, 2, 3];
            if (extra) Object.assign(comp, extra);
''', u'''            const comp = { id: genCompId(), type: type, style: style, enabled: true, col: c, row: r, w: w, h: h };
            if (extra) Object.assign(comp, extra);
''')
sub(u'''        const comp = { id: genCompId(), type: type, style: style, enabled: true, col: 0, row: 0, w: w, h: h };
        if (type === 'relays') comp.order = order || [1, 2, 3];
        if (extra) Object.assign(comp, extra);
''', u'''        const comp = { id: genCompId(), type: type, style: style, enabled: true, col: 0, row: 0, w: w, h: h };
        if (extra) Object.assign(comp, extra);
''')

# ---------- applyPreset ----------
sub(u'''        if (preset === 'pills') {
          for (let ch = 1; ch <= 3; ch++) {
            placePresetComp(screen, 'entity', '', screen.grid.cols, 1, null, {
              domain: 'relay', relay_idx: ch, name: '', icon: '',
              options: { show_actions: 0, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] }
            });
          }
        } else {
          const colW = Math.max(1, Math.floor(screen.grid.cols / 3));
          const colH = Math.max(1, Math.min(2, screen.grid.rows - 1));
          for (let ch = 1; ch <= 3; ch++) {
            placePresetComp(screen, 'entity', '', colW, colH, null, {
              domain: 'relay', relay_idx: ch, name: '', icon: '',
              options: { show_actions: 0, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] }
            });
          }
        }
''', u'''        if (preset === 'pills') {
          for (let n = 0; n < 3; n++) {
            placePresetComp(screen, 'entity', '', screen.grid.cols, 1, {
              domain: 'light', name: '', icon: '',
              options: { show_actions: 1, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] }
            });
          }
        } else {
          const colW = Math.max(1, Math.floor(screen.grid.cols / 3));
          const colH = Math.max(1, Math.min(2, screen.grid.rows - 1));
          for (let n = 0; n < 3; n++) {
            placePresetComp(screen, 'entity', '', colW, colH, {
              domain: 'light', name: '', icon: '',
              options: { show_actions: 1, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] }
            });
          }
        }
''')

# ---------- layoutPresetEntityComp ----------
sub(u'''        entity_id: '', domain: 'light', relay_idx: 1, name: '', icon: '',
''', u'''        entity_id: '', domain: 'light', name: '', icon: '',
''')

# ---------- serializeLayoutV2 ----------
sub(u'''            out.entity_id = c.entity_id || '';
            out.domain = c.domain || 'light';
            out.relay_idx = Math.min(3, Math.max(1, Number(c.relay_idx) || 1));
            out.name = c.name || '';
            out.icon = c.icon || '';
            const opts = c.options || {};
            if (out.domain === 'relay') out.entity_id = '';
''', u'''            out.entity_id = c.entity_id || '';
            out.domain = c.domain || 'light';
            out.name = c.name || '';
            out.icon = c.icon || '';
            const opts = c.options || {};
''')
sub(u'''          } else if (c.type === 'relays') {
            out.order = normalizeRelayOrder(c.order);
          }
''', '')

# ---------- saveLayoutP0 ----------
sub(u'''          if (!res || !res.ok) throw new Error((res && res.msg) || '设备未确认写入');
          g_relayOrder = deriveRelayOrder();
          renderOverviewRelays();
          showToast('🎉 首页布局已保存并推送到对讲机,重新进入首页即生效！');
''', u'''          if (!res || !res.ok) throw new Error((res && res.msg) || '设备未确认写入');
          showToast('🎉 首页布局已保存并推送到对讲机,重新进入首页即生效！');
''')

# ---------- migrateV1toV2 ----------
sub(u'''      const ro = c.relays;
      if (ro && typeof ro === 'object') {
        const ord = normalizeRelayOrder(ro.order);
        const col = Math.max(0, Math.min(5, pxToGrid(Number(ro.x) || 12)));
        const row = Math.max(0, Math.min(5, pxToGrid(Number(ro.y) || 12)));
        let w = Math.max(1, Math.min(6 - col, pxToCells(Number(ro.w) || 66)));
        let h = Math.max(1, Math.min(6 - row, pxToCells(Number(ro.h) || 66)));
        const isRows = (ro.style === 'card_rows');
        let colSum = 0, rowSum = 0;
        for (let rk = 0; rk < 3; rk++) {
          const ch = ord[rk];
          let rcol = col, rrow = row, rw = w, rh = h;
          if (isRows) {
            const hChunk = (rk === 2 && h >= 3) ? (h - rowSum) : Math.max(1, Math.floor(h / 3));
            rrow = row + rowSum; rh = hChunk; rowSum += hChunk;
          } else {
            const wChunk = (rk === 2 && w >= 3) ? (w - colSum) : Math.max(1, Math.floor(w / 3));
            rcol = col + colSum; rw = wChunk; colSum += wChunk;
          }
          comps.push({
            id: 'c_relay_' + ch,
            type: 'entity',
            domain: 'relay',
            relay_idx: ch,
            enabled: ro.enabled !== false,
            col: rcol, row: rrow, w: rw, h: rh,
            name: '', icon: '',
            options: { show_actions: 0, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] }
          });
        }
      }
''', '')

# ---------- sanitizeLayoutV2 toast relays migration ----------
sub(u'''          if (c.type === 'relays') {
            // Auto-migrate legacy 3-in-1 relays component into 3 separate single-relay entity components
            const ord = normalizeRelayOrder(c.order);
            const isRows = (c.style === 'card_rows');
            const origCol = Math.max(0, Math.min(cols - 1, Number(c.col) || 0));
            const origRow = Math.max(0, Math.min(rows - 1, Number(c.row) || 0));
            const origW = Math.max(1, Math.min(cols - origCol, Number(c.w) || 1));
            const origH = Math.max(1, Math.min(rows - origRow, Number(c.h) || 1));
            let colSum = 0, rowSum = 0;
            for (let rk = 0; rk < 3; rk++) {
              const ch = ord[rk];
              let col = origCol, row = origRow, w = origW, h = origH;
              if (isRows) {
                const hChunk = (rk === 2 && origH >= 3) ? (origH - rowSum) : Math.max(1, Math.floor(origH / 3));
                row = origRow + rowSum;
                h = hChunk;
                rowSum += hChunk;
              } else {
                const wChunk = (rk === 2 && origW >= 3) ? (origW - colSum) : Math.max(1, Math.floor(origW / 3));
                col = origCol + colSum;
                w = wChunk;
                colSum += wChunk;
              }
              components.push({
                id: (c.id || 'c_relay') + '_' + ch,
                type: 'entity',
                domain: 'relay',
                relay_idx: ch,
                name: '',
                icon: '',
                enabled: c.enabled !== false,
                col: Math.max(0, Math.min(cols - 1, col)),
                row: Math.max(0, Math.min(rows - 1, row)),
                w: Math.max(1, Math.min(cols - col, w)),
                h: Math.max(1, Math.min(rows - row, h)),
                options: { show_actions: 0, action_mode: 0, motor_layout: 0, show_light: 0, light_entity_id: '', bg: '', border: '', bg_image: '', actions: [] }
              });
            }
            return;
          }
''', '')

# ---------- sanitize entity branch (relay → light migration) ----------
sub(u'''            comp.entity_id = c.entity_id || '';
            comp.domain = c.domain || 'light';
            comp.relay_idx = Math.min(3, Math.max(1, Number(c.relay_idx) || 1));
            comp.name = c.name || '';
            comp.icon = c.icon || '';
            const o = c.options || {};
            if (comp.domain === 'relay') comp.entity_id = '';
''', u'''            comp.entity_id = c.entity_id || '';
            comp.domain = (c.domain === 'relay') ? 'light' : (c.domain || 'light');
            comp.name = c.name || '';
            comp.icon = c.icon || '';
            const o = c.options || {};
''')

# ---------- applyLayoutToUI (renderOverviewRelays already removed by regex above) ----------
sub(u'''      g_relayOrder = deriveRelayOrder();
''', '')

# ---------- deriveRelayOrder ----------
sub(u'''    function deriveRelayOrder() {
      if (g_layoutP0 && Array.isArray(g_layoutP0.screens) && g_layoutP0.screens.length > 0) {
        const defScreen = g_layoutP0.screens.find(s => s.id === g_layoutP0.default_screen) || g_layoutP0.screens[0];
        if (defScreen && Array.isArray(defScreen.components)) {
          const relays = defScreen.components.find(c => c.type === 'relays');
          if (relays && Array.isArray(relays.order) && relays.order.length > 0) {
            return normalizeRelayOrder(relays.order);
          }
          const relayComps = defScreen.components
            .filter(c => c.type === 'entity' && c.domain === 'relay' && c.relay_idx >= 1 && c.relay_idx <= 3)
            .sort((a, b) => (a.row * 100 + a.col) - (b.row * 100 + b.col));
          if (relayComps.length > 0) {
            return normalizeRelayOrder(relayComps.map(c => Number(c.relay_idx)));
          }
        }
      }
      return [1, 2, 3];
    }
''', '')

# ---------- resetComponentDimensions ----------
sub(u'''      if (comp.type === 'clock') { comp.w = Math.min(2, screen.grid.cols); comp.h = 1; }
      else if (comp.type === 'relays') { comp.w = screen.grid.cols; comp.h = Math.max(1, Math.min(2, screen.grid.rows - comp.row)); }
      else { comp.w = 1; comp.h = 1; }
''', u'''      if (comp.type === 'clock') { comp.w = Math.min(2, screen.grid.cols); comp.h = 1; }
      else { comp.w = 1; comp.h = 1; }
''')

# ---------- HA token round-trip ----------
sub(u'''    function loadHaConfig() {
      fetch('/api/ha_cfg', { cache: 'no-store' })
        .then(res => res.json())
        .then(data => {
          if (data.host) document.getElementById('haUrlInput').value = 'http://' + data.host + (data.port ? ':' + data.port : '');
        }).catch(() => {});
    }
''', u'''    function loadHaConfig() {
      fetch('/api/ha_cfg', { cache: 'no-store' })
        .then(res => res.json())
        .then(data => {
          if (data.host) document.getElementById('haUrlInput').value = 'http://' + data.host + (data.port ? ':' + data.port : '');
          const tok = document.getElementById('haTokenInput');
          if (tok && data.token) tok.value = data.token;
        }).catch(() => {});
    }
''')

io.open(p, "w", encoding="utf-8", newline="\r\n").write(s)
print("OK: %d -> %d bytes (%.1fKB saved)" % (len(orig), len(s), (len(orig) - len(s)) / 1024.0))