# -*- coding: utf-8 -*-
"""
make_s1e_intercom.py — 把 Aqara S1E 的 index.html(7050 行工作副本)
按已确认的裁剪表改造成 立林 AK37E 对讲机 Web 控制台。

裁剪表(用户已确认):
  保留:   #1 全局状态 header / 投屏+触控 / 专属投屏
         #2 屏幕卡片(改为 /api/records 门禁呼叫记录)
         #3 HA 服务连接(改 /api/ha_cfg)
         #5 资源监视+重启(改 /api/stat,/api/act)
         #7 通知中心(映射呼叫/报警记录)
         #8 布局编辑器(纯 Web localStorage)
  新增:   WiFi / eth0 联网页(复用 /api/wifi/*,/api/eth/*)
  裁剪:   #3 其余 继电器/功率/温度/开关改名/锁屏设置/默认页/DND/PIN/
          flash日志/HomeKit(#6)/Aqara云(#5)/OTA(#4)/备份(#10)/
          黑匣子(#9)/终端(#11)/动效实验室(#13)/YAML集成/盐水未(空)
  安全约束: 不做 close 恢复出厂 / 不做 uninstall / 终端 exec_cmd 全裁

操作说明: 全部按“唯一锚点子串”而非行号手术,先后序遍历,
        锚点不变量保证位置不漂移;包含 self-check。
"""
import os
import re

_BASE = os.path.dirname(os.path.abspath(__file__))          # .../intercom/s1e_web(自定位)
SRC = os.path.join(_BASE, 'index.html')
DST = os.path.normpath(os.path.join(_BASE, '..', 'web', 'index.html'))

src = open(SRC, encoding="utf-8").read()

# ---------------------------------------------------------------- helpers
def exact(count, old, new):
    """全局精确替换,校验出现次数==count。"""
    n = src.count(old)
    assert n == count, f"exact[{count}] 命中 {n}: {old[:60]!r}"
    return src.replace(old, new)

def cut(start_marker, end_marker, replacement):
    """把 [start_marker 开头 .. end_marker 开头) 的整段替换成 replacement,end_marker 保留。"""
    i = src.find(start_marker)
    assert i >= 0, f"start 未命中: {start_marker[:70]!r}"
    j = src.find(end_marker, i + len(start_marker))
    assert j > i, f"end 未命中: {end_marker[:70]!r}"
    assert src[:i].count(start_marker) == 0 or True  # 无歧义性校验放下面
    # 校验 start 唯一
    assert src.find(start_marker, i + len(start_marker)) < 0, f"start 非唯一: {start_marker[:70]!r}"
    return src[:i] + replacement + src[j:]

# ---------------------------------------------------------------- HTML ops (文档序)
# 0. 全局文案
src = exact(1, "<title>Aqara S1E 智能中控管理控制台</title>", "<title>立林 AK3760E 智能对讲机 · Web 控制台</title>")
src = exact(1, "🔴 30 FPS 实时视频推流 (Hardware DMA Direct Stream)", "🔴 等待画面...")
src = exact(1, "S1E 实时投屏", "对讲机实时投屏 (1024×600)")
src = exact(1,
    "    Aqara S1E Custom Firmware <span id=\"footerVersion\" style=\"color:#38bdf8;font-weight:600;\">v2.2.5</span> · 60 FPS Native ARM C Engine · Open Source",
    "    立林 LEELEN AK3760E 智能对讲机 Web 控制台 <span id=\"footerVersion\" style=\"color:#38bdf8;font-weight:600;\">读取中...</span> · LVGL v8 · AnyCloud Linux")

# 1. header: 品牌 + 导航条
# 注意 cut 到 nav-tabs 开头为止(不是 </header>),避免吞掉导航条;
# replacement 自含 appVersionBadge 徽章 + 两个 </div> + 在线徽章 + .brand 闭合
src = cut(
    "          <h1>Aqara S1E 自研智能中控</h1>",
    "    <div class=\"nav-tabs\">",
    """          <h1>立林 LEELEN 智能对讲机控制台</h1>
          <span class="brand-badge" id="appVersionBadge" style="background:rgba(56,189,248,0.2);color:#38bdf8;border-color:rgba(56,189,248,0.4);font-weight:700;">读取中...</span>
        </div>
      </div>
      <span class="brand-badge" style="background:rgba(34,197,94,0.15);color:#4ade80;border-color:rgba(34,197,94,0.3);">在线运行中</span>
    </div>
""")

src = cut(
    "    <div class=\"nav-tabs\">",
    "  </header>",
    """    <div class="nav-tabs">
      <button class="tab-btn active" onclick="switchTab('screen', this)">🖥️ 实时监视与触控</button>
      <button class="tab-btn" style="background:rgba(56,189,248,0.12);color:#38bdf8;" onclick="openDedicatedScreencast()">📱 专属交互投屏</button>
      <button class="tab-btn" onclick="switchTab('editor', this)">🎨 排版设计器</button>
      <button class="tab-btn" onclick="switchTab('ha_config', this)">⚙️ HA 实体与模板</button>
      <button class="tab-btn" onclick="switchTab('settings', this)">🛠️ 设置</button>
      <button class="tab-btn" onclick="switchTab('network', this)">🌐 网络与联网</button>
      <button class="tab-btn" onclick="switchTab('system', this)">📊 系统状态</button>
    </div>
""")

# 2. 主画布宽高 1024x600
src = exact(1, '<canvas id="liveScreenCanvas" width="480" height="480"',
            '<canvas id="liveScreenCanvas" width="1024" height="600"')
src = exact(1, '<canvas id="dedicatedScreenCanvas" width="480" height="480"',
            '<canvas id="dedicatedScreenCanvas" width="1024" height="600"')

# 3. 屏顶部按钮行(工装条): 去掉 设置/控制中心/通知中心/动效实验室/翻页
# 注意 end marker 是 8 空格缩进的 <div class="control-panel">(行394),不是 12 空格
src = cut(
    "            <div style=\"display:flex;gap:6px;flex-wrap:wrap;justify-content:flex-end;\">",
    "        <div class=\"control-panel\">",
    """            <div style="display:flex;gap:6px;flex-wrap:wrap;justify-content:flex-end;">
              <button class="btn-secondary" style="padding:4px 8px;font-size:12px;" onclick="injectSwipe('up')" title="上滑返回首页/解锁">🏠 返回首页</button>
              <button class="btn-secondary" style="padding:4px 8px;font-size:12px;color:#f59e0b;" onclick="setScreenPower(0)" title="熄灭屏幕(待机)">🌙 待机</button>
              <button class="btn-secondary" style="padding:4px 8px;font-size:12px;color:#06b6d4;" onclick="updateSnapshot()" title="下载当前屏幕截图 PNG">📷 截图</button>
            </div>
          </div>
        </div>

""")

# 4. 控制面板: 删 过温条/能量卡/3路继电器卡/命名配置卡/快捷硬件卡
# end marker 落在【通知卡】的三行唯一开头(cut 保留它,通知卡整体留给 #5),
# 这样快捷硬件卡 521-530 的 div 连同其闭合一起被裁掉,不残留孤儿 <span>/</div>。
# 注意: 原开关重命名卡内嵌的 <style> icon-picker CSS(466-481)被编辑器
# entityIconPicker(行759)复用,必须在此处重新放一份(它们作用于全局)。
src = cut(
    "          <!-- High-Temperature Alarm & Safe Protection Banner -->",
    "          <div class=\"glass-card\">\n            <div class=\"card-title\">\n              <span>🔔 RESTful API 屏幕通知 & 门铃抓拍</span>",
    """          <style>
            .icon-picker { display:flex; gap:8px; flex-wrap:wrap; margin-top:6px; }
            .icon-pick-btn {
              display:flex; flex-direction:column; align-items:center; gap:4px;
              padding:6px 8px; border-radius:10px; border:2px solid transparent;
              background:rgba(15,23,42,0.6); cursor:pointer; transition:all .2s;
              min-width:58px;
            }
            .icon-pick-btn:hover { border-color:#38bdf8; background:rgba(56,189,248,0.12); }
            .icon-pick-btn.selected { border-color:#38bdf8; background:rgba(56,189,248,0.2); box-shadow:0 0 10px rgba(56,189,248,0.3); }
            .icon-pick-btn img { width:26px; height:26px; image-rendering:pixelated; filter:drop-shadow(0 0 2px rgba(56,189,248,0.5)); }
            .icon-pick-btn span { font-size:11px; color:#94a3b8; white-space:nowrap; }
            .icon-pick-btn.selected span { color:#38bdf8; font-weight:600; }
          </style>
""")

# 5. 通知卡 -> 门禁呼叫/报警记录卡
# start 从【通知卡】完整 card-title 三行开始(上一刀端 marker 保留处),
# end 到 Tab 2 注释;删除 532-594 整卡(含 5 个闭合 div),
# replacement 自含完整玻璃卡(标题双 span + 主体)并以 6 个闭合收尾,
# div 平衡: 开3(glass/card-title/body) 闭6(3自含 + control-panel/grid/tab)。
src = cut(
    "          <div class=\"glass-card\">\n            <div class=\"card-title\">\n              <span>🔔 RESTful API 屏幕通知 & 门铃抓拍</span>",
    "    <!-- Tab 2: Visual Layout Editor",
    """          <div class="glass-card">
            <div class="card-title">
              <span>📜 门禁呼叫 / 报警记录</span>
              <span style="font-size:12px;color:var(--accent-cyan);">从设备 /etc/config/intercom 读取 · 最新在前</span>
            </div>
            <div style="display:flex;flex-direction:column;gap:10px;margin-top:10px;">
              <div style="display:flex;justify-content:space-between;align-items:center;">
                <span style="font-size:12px;color:var(--text-muted);">呼入/免扰呼叫与报警事件由 ic_log 落盘记录</span>
                <div style="display:flex;gap:8px;">
                  <button class="btn-secondary" style="padding:4px 8px;font-size:11px;" onclick="loadNotifyHistoryUI()">🔄 刷新</button>
                  <button class="btn-secondary" style="padding:4px 8px;font-size:11px;color:#f87171;" onclick="clearNotifyHistoryUI()">🗑️ 清空记录</button>
                </div>
              </div>
              <div id="notifyHistoryContainer" style="max-height:220px;overflow-y:auto;display:flex;flex-direction:column;gap:4px;font-size:12px;">
                <div style="color:var(--text-secondary);text-align:center;padding:10px;">加载中...</div>
              </div>
            </div>
          </div>
        </div>
      </div>
    </div>
""")

# 6. HA 配置: 删 暴露实体大图 + 锁屏自定义信息卡 + 默认主页选择器
src = cut(
    "          <div style=\"display:flex;justify-content:space-between;align-items:center;margin-bottom:10px;flex-wrap:wrap;gap:8px;\">",
    "          <button class=\"btn-secondary\" style=\"border-color:#f43f5e;color:#fda4af;\" onclick=\"clearAllCards()\">",
    """          <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:10px;flex-wrap:wrap;gap:8px;">
            <div style="font-size:13px;font-weight:600;color:#38bdf8;display:flex;align-items:center;gap:6px;">
              <span>🤖 对讲机自动暴露给 HA 的实体</span>
              <span class="badge" style="background:#065f46;color:#6ee7b7;font-size:11px;">经内置 HA 守护进程同步</span>
            </div>
          </div>
          <div style="font-size:12px;color:#94a3b8;line-height:1.8;">
            <code style="color:#38bdf8;">sensor.leelen_call_state</code> 呼叫状态 ·
            <code style="color:#38bdf8;">switch.leelen_unlock</code> 远程开锁 ·
            <code style="color:#38bdf8;">switch.leelen_dnd</code> 免扰 ·
            <code style="color:#38bdf8;">sensor.leelen_key_event</code> 按键事件 ·
            <code style="color:#38bdf8;">camera.*</code> 镜头实体。<br>
            下方卡片即为对讲机屏上 Dashboard 的设备卡片,可添加/排序/改类型。
          </div>
        </div>
      </div>

      <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:20px;flex-wrap:wrap;gap:12px;">
        <div>
          <h2 style="font-size:18px;">📱 对讲机屏上 Dashboard 设备卡片</h2>
          <span style="font-size:13px;color:var(--text-muted);" id="cardsSummary">正在读取已配置卡片...</span>
        </div>
        <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center;">
""")

# 7. 设置标签页整个替换: 只留亮度(即改即存) + 重启
src = cut(
    "    <div id=\"tab-settings\" class=\"tab-content\">",
    "    <!-- Tab: Full Backup & Restore -->",
    """    <div id="tab-settings" class="tab-content">
      <div class="control-panel" style="max-width:600px;">
        <div class="glass-card">
          <div class="card-title"><span>💡 屏幕亮度调节</span><span id="txtBrightness">80%</span></div>
          <input type="range" id="rngBrightness" min="5" max="100" value="80" class="form-input" oninput="document.getElementById('txtBrightness').innerText=this.value+'%'" onchange="setBrightnessNow()">
          <div style="font-size:11px;color:#94a3b8;margin-top:6px;">松开发送即改即存 (POST /api/backlight · 仅运行时生效)</div>
        </div>
        <div class="glass-card">
          <div class="card-title"><span>🔄 系统重启</span></div>
          <div style="display:flex;gap:10px;flex-wrap:wrap;">
            <button class="btn-secondary" style="border-color:#eab308;color:#fef08a;" onclick="confirmReboot()">🔄 重启系统</button>
          </div>
          <div style="font-size:11px;color:#94a3b8;margin-top:8px;line-height:1.6;">当前系统经内存(RAM)启动:重启后回到内存系统,不写入 SPI Flash,所有配置仍保存在 /etc/config/intercom。</div>
        </div>
      </div>
    </div>
""")

# 8. 备份标签页整卡删除
src = cut(
    "    <!-- Tab: Full Backup & Restore -->",
    "    <!-- Tab 5: System -->",
    "")

# 9. 系统标签页整卡替换(资源监视 + 重启说明)
src = cut(
    "    <div id=\"tab-system\" class=\"tab-content\">",
    "    <!-- Tab: Flight Recorder & Long-Term Diagnostics -->",
    """    <div id="tab-system" class="tab-content">
      <div class="control-panel">
        <div class="glass-card">
          <div class="card-title"><span>📊 系统资源监视</span><span style="font-size:12px;color:#34d399;">RAM 启动 · 零 Flash 写入</span></div>
          <div class="stats-grid">
            <div class="stat-box"><div class="stat-label">对讲机固件版本</div><div class="stat-value" id="statAppVersion" style="color:#38bdf8;font-size:18px;">读取中...</div></div>
            <div class="stat-box"><div class="stat-label">RAM 占用</div><div class="stat-value" id="statMem">--%</div></div>
            <div class="stat-box"><div class="stat-label">系统负载 (1/5/15m)</div><div class="stat-value" id="statLoad" style="font-size:14px;">--</div></div>
            <div class="stat-box"><div class="stat-label">已运行</div><div class="stat-value" id="statUptime" style="font-size:14px;">--</div></div>
            <div class="stat-box"><div class="stat-label">渲染引擎</div><div class="stat-value" style="font-size:14px;">LVGL v8 · Native ARM C</div></div>
          </div>
        </div>
        <div class="glass-card">
          <div class="card-title"><span>🔄 系统重启</span></div>
          <div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center;">
            <button class="btn-secondary" style="border-color:#eab308;color:#fef08a;" onclick="confirmReboot()">🔄 重启系统</button>
            <span style="font-size:11px;color:#64748b;">重启动作只发系统调用,不写 flash、不 saveenv</span>
          </div>
        </div>
      </div>
    </div>
""")

# 10. 新增 网络标签页(插到系统页之前)
src = cut(
    "    <!-- Tab 5: System -->",
    "    <div id=\"tab-system\" class=\"tab-content\">",
    """    <!-- Tab: Network (WiFi / eth0) -->
    <div id="tab-network" class="tab-content">
      <div class="control-panel" style="max-width:760px;">
        <div class="glass-card">
          <div class="card-title"><span>📶 WiFi 无线联网</span><span id="netWifiState" style="font-size:12px;color:#94a3b8;">读取中...</span></div>
          <div style="display:flex;gap:10px;margin-top:10px;flex-wrap:wrap;">
            <input type="text" id="netWifiSsid" class="form-input" placeholder="WiFi 名称 (SSID)" style="flex:2;min-width:160px;">
            <input type="password" id="netWifiPsk" class="form-input" placeholder="密码 (开放网络留空)" style="flex:2;min-width:160px;">
            <button class="btn-primary" onclick="wifiSave()">连接</button>
            <button class="btn-secondary" onclick="wifiScan()">扫描</button>
          </div>
          <div id="netWifiList" style="margin-top:10px;"></div>
        </div>
        <div class="glass-card">
          <div class="card-title"><span>🔌 有线以太网 (eth0)</span><span id="netEthState" style="font-size:12px;color:#34d399;">--</span></div>
          <div style="display:flex;gap:20px;margin:10px 0;">
            <label style="font-size:13px;color:#cbd5e1;"><input type="radio" name="netEthMode" value="1" checked> DHCP (自动)</label>
            <label style="font-size:13px;color:#cbd5e1;"><input type="radio" name="netEthMode" value="0"> 静态 IP</label>
          </div>
          <div style="display:grid;grid-template-columns:1fr 1fr;gap:10px;">
            <input type="text" id="netEthIp" class="form-input" placeholder="IP 地址">
            <input type="text" id="netEthMask" class="form-input" placeholder="子网掩码">
            <input type="text" id="netEthGw" class="form-input" placeholder="网关">
            <input type="text" id="netEthDns" class="form-input" placeholder="DNS">
          </div>
          <div style="display:flex;gap:10px;margin-top:12px;">
            <button class="btn-primary" onclick="ethSave()">应用</button>
            <button class="btn-secondary" onclick="ethReload()">刷新状态</button>
          </div>
        </div>
      </div>
    </div>

    <!-- Tab 5: System -->
""")

# 11. 黑匣子 + 终端 两卡整删,恢复 </main>
src = cut(
    "    <!-- Tab: Flight Recorder & Long-Term Diagnostics -->",
    "  <!-- Dedicated Screencast Fullscreen Studio Modal -->",
    "  </main>\n\n  ")

# 12. 专属投屏弹窗: 标题 + 快捷键尺条
src = exact(1, "S1E 专属远程交互投屏", "对讲机远程交互投屏")
src = exact(1, "原尺寸 (480x480)", "原尺寸 (1024x600)")
src = exact(1, "<!-- S1E Device Bezel & Canvas Frame -->", "<!-- 设备边框与投屏画布 -->")
src = cut(
    "      <!-- Quick Virtual Gesture Toolbar -->",
    "  <!-- Home Assistant YAML Package Modal -->",
    """      <!-- 快捷键工具栏 -->
      <div style="margin-top:16px;display:flex;gap:8px;flex-wrap:wrap;justify-content:center;max-width:540px;">
        <button class="btn-secondary" style="padding:6px 12px;font-size:12px;" onclick="injectSwipe('up')" title="向上滑动 (返回首页/解锁)">🏠 返回主页 (↑)</button>
        <button class="btn-secondary" style="padding:6px 12px;font-size:12px;color:#f59e0b;" onclick="setScreenPower(0)" title="熄灭屏幕">🌙 熄屏</button>
        <button class="btn-secondary" style="padding:6px 12px;font-size:12px;color:#06b6d4;" onclick="updateSnapshot()" title="下载屏幕截图">📷 截图</button>
      </div>
    </div>
  </div>

""")

# 13. HA YAML 弹窗 整删
src = cut(
    "  <!-- Home Assistant YAML Package Modal -->",
    "  <!-- Animation Lab Modal -->",
    "")

# 14. 动效实验室弹窗 整删
src = cut(
    "  <!-- Animation Lab Modal -->",
    "  <div id=\"toast\"></div>",
    "")

# 14.5 RESTful remap(全部落在保留区,可安全提前替换)
# a. fetchHaEntitiesSafely(4832): get_ha_entities -> /api/entities
src = exact(1, "fetch('/cgi-bin/api.cgi?action=get_ha_entities')", "fetch('/api/entities')")
# b. loadCards(5235): get_cards -> /api/cards
# (第二处 6606 在 refreshBackupOverview 内,最终被 AL 删除,一并替换无害)
src = exact(2, "fetch('/cgi-bin/api.cgi?action=get_cards')", "fetch('/api/cards')")
# c. saveCardsConfig(5378): 无 bulk save -> diff 同步 (GET 现状 -> POST 新增/改名 -> DELETE 移除)
src = cut(
    "    function saveCardsConfig(silent = false, customMsg = '') {",
    "    // Icon definitions: maps internal key -> {aqara, label}",
    """    function saveCardsConfig(silent = false, customMsg = '') {
      // 对讲机后端无 bulk save: 先 GET 现状, diff 出新增/改名(要 POST)与移除(要 DELETE)卡片
      fetch('/api/cards', { cache: 'no-store' })
        .then(r => r.json())
        .then(remote => {
          const remArr = Array.isArray(remote) ? remote : [];
          const remSet = new Set(remArr.map(c => c.entity_id));
          const locSet = new Set(g_cards.map(c => c.entity_id));
          const toPost = g_cards.filter(c => !remSet.has(c.entity_id) ||
            (remArr.find(r => r.entity_id === c.entity_id &&
              (r.name !== (c.name || c.entity_id) || (r.area || '') !== (c.area || '')))));
          const toDel = remArr.filter(r => !locSet.has(r.entity_id));
          return toDel.reduce((p, r) =>
            p.then(() => fetch('/api/cards?entity_id=' + encodeURIComponent(r.entity_id), { method: 'DELETE' })), Promise.resolve())
          .then(() => toPost.reduce((p, c) =>
            p.then(() => fetch('/api/cards', {
              method: 'POST',
              headers: { 'Content-Type': 'application/json' },
              body: JSON.stringify({ entity_id: c.entity_id, name: c.name || c.entity_id, area: c.area || '' })
            }).then(r => r.json())), Promise.resolve()));
        })
        .then(() => {
          if (!silent) {
            showToast(customMsg || '🎉 卡片配置已同步到对讲机 Dashboard！');
          } else if (customMsg) {
            showToast(customMsg);
          }
        }).catch(e => showToast('保存失败: ' + e));
    }

""")
# d. buildIconPicker(5449): get_icon 图标库裁剪 -> 图标位改纯文字
src = exact(1, "        img.src = `/cgi-bin/api.cgi?action=get_icon&name=${icon.aqara}`;",
            "        img.style.display = 'none'; // 对讲机无 get_icon 后端: 图标位纯文字,避免破图")

# 14.6 布局编辑器背景图本地化: S1E 上传到设备 /data/scripts/bg/; 对讲机无此后端
#    -> 上传改存 localStorage(data URL), 预览 thumb 从 localStorage 解析
# a. bgImageThumbUrl(2966): up: 前缀 -> localStorage 数据; 内置钥匙不再指设备文件(破图)
src = exact(1,
    "    // Editor preview URL for a bg_image key (built-in/layout -> bg/<key>_nor.png, upload -> bg/<file>)\n"
    "    const bgImageThumbUrl = key => key ? ((key.indexOf('up:') === 0) ? ('bg/' + key.slice(3)) : ('bg/' + key + '_nor.png')) : '';",
    """    // Editor preview URL for a bg_image key (upload -> localStorage data URL; 内置钥 -> 空,避免破图)
    const bgImageThumbUrl = key => {
      if (!key) return '';
      if (key.indexOf('up:') === 0) {
        try { const m = JSON.parse(localStorage.getItem('ic_layout_bg') || '{}'); return m[key.slice(3)] || ''; }
        catch (e) { return ''; }
      }
      return '';
    };""")
# b. upload 处理器(3920): fetch api.cgi -> FileReader data URL 落 localStorage
src = cut(
    "          cv.toBlob(function(blob) {\n"
    "            if (!blob) { showToast('⚠️ 图片转换失败', true); return; }\n"
    "            const fname = 'bg_' + Date.now().toString(36) + '.png';\n"
    "            // upload_file expects the RAW binary body; name param sets /data/scripts/bg/<fname>\n"
    "            fetch('api.cgi?action=upload_file&name=bg/' + fname, { method: 'POST', body: blob })",
    "          }, 'image/png');",
    """          cv.toBlob(function(blob) {
            if (!blob) { showToast('⚠️ 图片转换失败', true); return; }
            const fname = 'bg_' + Date.now().toString(36) + '.png';
            // 对讲机无 upload_file 后端: data URL 存 localStorage(编辑器预览用)
            const rd = new FileReader();
            rd.onload = function(ev) {
              const comp = g_selectedComp ? findCompById(g_selectedComp) : null;
              if (comp && comp.type === 'entity') {
                if (!comp.options) comp.options = {};
                comp.options.bg_image = 'up:' + fname;
                try {
                  const m = JSON.parse(localStorage.getItem('ic_layout_bg') || '{}');
                  m[fname] = ev.target.result;
                  localStorage.setItem('ic_layout_bg', JSON.stringify(m));
                } catch (e) {}
              }
              refreshEntityBgImagePicker();
              showToast('📤 背景图片已本地保存(仅编辑器预览)');
              renderEditorCanvas();
              renderScreenTabs();
            };
            rd.onerror = function() { showToast('⚠️ 图片转换失败', true); };
            rd.readAsDataURL(blob);
          // (原 "}, 'image/png');" 闭合 cv.toBlob 由保留的 end_marker 提供)
""")
# c. console.warn 文案(4840) 同步新端点
src = exact(1, "console.warn('JSON.parse error on get_ha_entities, repairing unescaped control chars...', e1);",
            "console.warn('JSON.parse error on /api/entities, repairing unescaped control chars...', e1);")

# ---------------------------------------------------------------- JS ops
# A. switchTab
src = cut(
    "    function switchTab(tab, btn) {",
    "    async function loadFlightRecorder() {",
    """    function switchTab(tab, btn) {
      g_activeTab = tab;
      document.querySelectorAll('.tab-btn').forEach(b => b.classList.remove('active'));
      document.querySelectorAll('.tab-content').forEach(c => c.classList.remove('active'));
      if (btn) {
        btn.classList.add('active');
      } else {
        const matchingBtn = document.querySelector(`.tab-btn[onclick*="'${tab}'"]`);
        if (matchingBtn) matchingBtn.classList.add('active');
      }
      const targetTab = document.getElementById('tab-' + tab);
      if (targetTab) targetTab.classList.add('active');

      if (tab === 'editor') {
        loadLayoutP0();
      } else if (tab === 'ha_config') {
        loadCards();
      } else if (tab === 'settings') {
        loadHardwareSettings();
      } else if (tab === 'network') {
        initNetworkTab();
      } else if (tab === 'system') {
        refreshStats();
      }
    }

""")

# B. 黑匣子 4 函数整删
src = cut(
    "    async function loadFlightRecorder() {",
    "    let _streamRunning = true;",
    "")

# C. sendTouch / injectSwipe
src = cut(
    "    function sendTouch(x1, y1, x2, y2) {",
    "    function openDedicatedScreencast() {",
    """    function sendTouch(x1, y1, x2, y2) {
      const sx = v => Math.round(v * (1024 / 480));
      const sy = v => Math.round(v * (600 / 480));
      const X1 = Math.max(0, Math.min(1023, sx(x1))), Y1 = Math.max(0, Math.min(599, sy(y1)));
      const X2 = Math.max(0, Math.min(1023, sx(x2))), Y2 = Math.max(0, Math.min(599, sy(y2)));
      fetch('/api/touch', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ x: X1, y: Y1, down: 1 }) }).catch(() => {});
      setTimeout(() => {
        fetch('/api/touch', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ x: X2, y: Y2, down: 0 }) }).catch(() => {});
      }, 80);
    }

    function injectSwipe(dir) {
      if (dir === 'up') {
        // 上滑返回首页 / 解锁
        sendTouch(240, 460, 240, 180);
      } else {
        showToast('该手势不适用于对讲机界面');
      }
    }

""")

# D. setScreencastScale (1024x600 等比)
src = cut(
    "    function setScreencastScale(val) {",
    "    // Keyboard bindings when dedicated screencast is open",
    """    function setScreencastScale(val) {
      const frame = document.getElementById('dedicatedFrame');
      if (!frame) return;
      const aspect = 1024 / 600;
      if (val === 'fit') {
        const maxH = window.innerHeight - 190;
        const maxW = window.innerWidth - 48;
        const w = Math.max(320, Math.min(maxW, maxH * aspect, 840));
        frame.style.width = w + 'px';
        frame.style.height = Math.round(w / aspect) + 'px';
      } else {
        const mult = parseFloat(val) || 1.0;
        const w = Math.round(760 * mult);
        frame.style.width = w + 'px';
        frame.style.height = Math.round(w / aspect) + 'px';
      }
    }

""")

# E. 键盘绑定(只留 Esc / 上滑)
src = cut(
    "    // Keyboard bindings when dedicated screencast is open",
    "    function attachTouchController(canvasElement, rippleContainerId) {",
    """    // 专属投屏下的键盘绑定: Esc 退出 / ↑ 返回主页
    window.addEventListener('keydown', (e) => {
      if (!_isDedicatedScreencastOpen) return;
      if (e.key === 'Escape') {
        closeDedicatedScreencast();
      } else if (e.key === 'ArrowUp') {
        e.preventDefault();
        injectSwipe('up');
      }
    });

""")

# F. 投射坐标 480->1024/600
src = exact(1, "const scaleX = 480 / rect.width;", "const scaleX = 1024 / rect.width;")
src = exact(1, "const scaleY = 480 / rect.height;", "const scaleY = 600 / rect.height;")
src = exact(1, "x: Math.min(480, Math.max(0, Math.round((clientX - rect.left) * scaleX))),",
            "x: Math.min(1023, Math.max(0, Math.round((clientX - rect.left) * scaleX))),")
src = exact(1, "y: Math.min(480, Math.max(0, Math.round((clientY - rect.top) * scaleY))),",
            "y: Math.min(599, Math.max(0, Math.round((clientY - rect.top) * scaleY))),")

# G. startLiveStream 整函数 -> PNG /api/frame 轮询
src = cut(
    "    function startLiveStream() {",
    "    function updateSnapshot() {",
    """    function startLiveStream() {
      const canvas1 = document.getElementById('liveScreenCanvas');
      const canvas2 = document.getElementById('dedicatedScreenCanvas');
      if (!canvas1) return;
      const ctx1 = canvas1.getContext('2d', { alpha: false });
      const ctx2 = canvas2 ? canvas2.getContext('2d', { alpha: false }) : null;

      // 防滚动触控同时挂到两画布(主画布 + 专属画布)
      attachTouchController(canvas1, null);
      if (canvas2) attachTouchController(canvas2, 'touchRippleContainer');

      let busy = false;

      async function streamLoop() {
        while (_streamRunning) {
          const tabScreen = document.getElementById('tab-screen');
          const isVisible = _isDedicatedScreencastOpen || (tabScreen && tabScreen.classList.contains('active') && !document.hidden);
          if (!isVisible) {
            await new Promise(r => setTimeout(r, 1000));
            continue;
          }
          if (busy) { await new Promise(r => setTimeout(r, 200)); continue; }
          busy = true;
          const t = Date.now();
          try {
            fetch('/api/frame?t=' + t, { cache: 'no-store' })
              .then(res => res.ok ? res.blob() : null)
              .then(blob => blob ? createImageBitmap(blob).then(bmp => { draw(bmp); bmp.close(); }) : null)
              .then(() => {
                _frameCount++;
                const now = performance.now();
                if (now - _lastFpsTime >= 1000) {
                  _actualFps = Math.round((_frameCount * 1000) / (now - _lastFpsTime));
                  _frameCount = 0;
                  _lastFpsTime = now;
                  const badge1 = document.getElementById('streamFps');
                  if (badge1) badge1.innerText = `🔴 ${_actualFps} FPS 实时投屏`;
                  const badge2 = document.getElementById('dedicatedFpsBadge');
                  if (badge2) badge2.innerText = `🔴 ${_actualFps} FPS`;
                }
              })
              .catch(() => {})
              .then(() => { busy = false; });
          } catch (e) {
            busy = false;
          }
          await new Promise(r => setTimeout(r, 250));
        }
      }

      function draw(bmp) {
        ctx1.drawImage(bmp, 0, 0, 1024, 600);
        if (_isDedicatedScreencastOpen && ctx2) ctx2.drawImage(bmp, 0, 0, 1024, 600);
      }

      streamLoop();
    }

""")

# H. updateSnapshot -> /api/snap
src = cut(
    "    function updateSnapshot() {",
    "    let g_relayNames = { 1: \"射灯\", 2: \"餐厅灯\", 3: \"厨房灯\" };",
    """    function updateSnapshot() {
      window.open('/api/snap?t=' + Date.now(), '_blank');
    }

""")

# I. 继电器先烈全删(S1E 物理继电器 relay_1/2/3 已于 2026-09-18 从 web/index.html 全量移除,
#    此处不再注入 g_relay*/renderOverviewRelays 占位;输出区整段置空)。
src = cut(
    "    let g_relayNames = { 1: \"射灯\", 2: \"餐厅灯\", 3: \"厨房灯\" };",
    "    function refreshStats() {",
    "")

# J. refreshStats -> /api/stat
src = cut(
    "    function refreshStats() {",
    "    function triggerTempAlarmTest() {",
    """    function refreshStats() {
      if (document.hidden) return;
      fetch('/api/stat', { cache: 'no-store' })
        .then(res => res.json())
        .then(data => {
          const mem = document.getElementById('statMem');
          if (mem && data.mem_pct !== undefined) mem.innerText = data.mem_pct + '%';
          const ver = document.getElementById('statAppVersion');
          if (ver && data.version) ver.innerText = data.version;
          const cpu = document.getElementById('statCpuTemp');
          if (cpu && data.cpu_temp) cpu.innerText = data.cpu_temp;
          const loadEl = document.getElementById('statLoad');
          if (loadEl && data.load1 !== undefined) loadEl.innerText = `${data.load1} / ${data.load5} / ${data.load15}`;
          const upEl = document.getElementById('statUptime');
          if (upEl && data.uptime) upEl.innerText = data.uptime;
        }).catch(() => {});
    }

""")

# K. 温度/继电器/页面注入 整删
src = cut(
    "    function triggerTempAlarmTest() {",
    "    function sendTestNotification() {",
    "")

# L. 通知发送 3 函数整删
src = cut(
    "    function sendTestNotification() {",
    "    function loadNotifyHistoryUI() {",
    "")

# M. 通知历史 -> 呼叫/报警记录
src = cut(
    "    function loadNotifyHistoryUI() {",
    "    function deleteNotifyItemUI(id, idx) {",
    """    function loadNotifyHistoryUI() {
      const con = document.getElementById('notifyHistoryContainer');
      if (!con) return;
      fetch('/api/records', { cache: 'no-store' })
        .then(res => res.json())
        .then(data => {
          const call = Array.isArray(data.call) ? data.call : [];
          const alarm = Array.isArray(data.alarm) ? data.alarm : [];
          if (call.length === 0 && alarm.length === 0) {
            con.innerHTML = '<div style="color:var(--text-secondary);text-align:center;padding:12px;">暂无呼叫/报警记录</div>';
            return;
          }
          let html = '';
          if (call.length) {
            html += '<div style="font-size:11px;font-weight:700;color:#38bdf8;margin:4px 0 2px;">📞 门禁呼叫 (' + call.length + ')</div>';
            html += call.map(l => '<div style="background:rgba(15,23,42,0.4);border:1px solid rgba(255,255,255,0.06);border-radius:6px;padding:4px 8px;font-family:monospace;font-size:11px;color:#cbd5e1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;">' + String(l).replace(/</g, '&lt;') + '</div>').join('');
          }
          if (alarm.length) {
            html += '<div style="font-size:11px;font-weight:700;color:#f87171;margin:6px 0 2px;">🚨 报警 (' + alarm.length + ')</div>';
            html += alarm.map(l => '<div style="background:rgba(127,29,29,0.3);border:1px solid rgba(239,68,68,0.2);border-radius:6px;padding:4px 8px;font-family:monospace;font-size:11px;color:#fecaca;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;">' + String(l).replace(/</g, '&lt;') + '</div>').join('');
          }
          con.innerHTML = html;
        }).catch(() => {
          con.innerHTML = '<div style="color:#ef4444;text-align:center;padding:10px;">加载记录失败</div>';
        });
    }

""")

# N. 单条删除通知 -> 无(后端只支持全清)
src = cut(
    "    function deleteNotifyItemUI(id, idx) {",
    "    function clearNotifyHistoryUI() {",
    "    function deleteNotifyItemUI(id, idx) { loadNotifyHistoryUI(); }\n\n")

# O. 清空通知 -> 清门禁记录
src = cut(
    "    function clearNotifyHistoryUI() {",
    "    function refreshEditorBg() {",
    """    function clearNotifyHistoryUI() {
      showModalConfirm(
        '清空呼叫/报警记录',
        '确认清空设备上所有门禁呼叫与报警记录吗？',
        () => {
          fetch('/api/records/clear', { method: 'POST' })
            .then(res => res.json())
            .then(() => {
              showToast('已清空全部呼叫/报警记录！');
              loadNotifyHistoryUI();
            }).catch(() => loadNotifyHistoryUI());
        },
        true,
        '🗑️'
      );
    }

""")

# P. 编辑器背景截图源
src = exact(1, "img.src = '/cgi-bin/api.cgi?action=snapshot&t=' + Date.now();",
            "img.src = '/api/snap?t=' + Date.now();")

# Q. saveLayoutP0 -> 推送设备 /api/home_layout(落盘 /etc/config/intercom/home_layout.json)
src = cut(
    "    function saveLayoutP0() {",
    "    function defaultLayoutV2() {",
    """    function saveLayoutP0() {
      if (!g_layoutP0 || !Array.isArray(g_layoutP0.screens) || g_layoutP0.screens.length === 0) {
        showToast('没有可保存的屏幕', true);
        return;
      }
      if (!g_layoutP0.screens.some(s => s.id === g_layoutP0.default_screen)) {
        g_layoutP0.default_screen = g_layoutP0.screens[0].id;
      }
      const payload = serializeLayoutV2();
      fetch('/api/home_layout', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(payload)
      })
        .then(res => res.json())
        .then(res => {
          if (!res || !res.ok) throw new Error((res && res.msg) || '设备未确认写入');
          showToast('🎉 首页布局已保存并推送到对讲机,重新进入首页即生效！');
          setTimeout(refreshEditorBg, 500);
        }).catch(e => showToast('保存失败: ' + e, true));
    }

""")

# R. loadLayoutP0 -> 从设备读取 /api/home_layout(无配置回落默认)
src = cut(
    "    function loadLayoutP0() {",
    "    function deriveRelayOrder() {",
    """    function loadLayoutP0() {
      refreshEditorBg();
      fetch('/api/home_layout', { cache: 'no-store' })
        .then(res => res.ok ? res.json() : null)
        .then(data => {
          if (data && Array.isArray(data.screens) && data.screens.length > 0) {
            g_layoutP0 = sanitizeLayoutV2(data);
          } else {
            g_layoutP0 = defaultLayoutV2();
          }
          applyLayoutToUI();
        })
        .catch(() => {
          try { g_layoutP0 = sanitizeLayoutV2(JSON.parse(localStorage.getItem('ic_layout_p0') || 'null')) || defaultLayoutV2(); }
          catch (e) { g_layoutP0 = defaultLayoutV2(); }
          applyLayoutToUI();
        });
    }

""")

# S. HA 连接: load/save -> /api/ha_cfg
src = cut(
    "    function loadHaConfig() {",
    "    let g_ha_yaml_cache = '';",
    """    function loadHaConfig() {
      fetch('/api/ha_cfg', { cache: 'no-store' })
        .then(res => res.json())
        .then(data => {
          if (data.host) document.getElementById('haUrlInput').value = 'http://' + data.host + (data.port ? ':' + data.port : '');
        }).catch(() => {});
    }

    function saveHaConfig() {
      const url = document.getElementById('haUrlInput').value.trim();
      const token = document.getElementById('haTokenInput').value.trim();
      let host = url, port = 8123;
      try {
        const u = new URL(url.includes('://') ? url : 'http://' + url);
        host = u.hostname; port = u.port ? parseInt(u.port) : 8123;
      } catch (e) {
        host = url.replace(/^https?:\\/\\//, '').split('/')[0].split(':')[0];
      }
      if (!host) { showToast('请输入 Home Assistant 服务器地址', true); return; }
      const payload = { host: host, port: port, enabled: 1 };
      if (token) payload.token = token;
      fetch('/api/ha_cfg', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify(payload)
      }).then(res => res.json())
        .then(() => {
          showToast('✅ Home Assistant 配置已保存并实时生效！');
          g_entities = [];
        }).catch(e => showToast('保存失败: ' + e, true));
    }

""")

# T. YAML 集成 5 函数 + syncHaEntitiesNow 整删
src = cut(
    "    let g_ha_yaml_cache = '';",
    "    let g_lockText = [];",
    "")

# U. lockText 维护: 删 lockTextEscape + loadLockTextConfig (保留 fetchHaEntitiesSafely)
src = cut(
    "    function lockTextEscape(value) {",
    "    function fetchHaEntitiesSafely() {",
    "")

# V. 删 ensureLockTextEntities..renderLockTextConfig(锁屏文字编辑已裁)
# 注意端 marker 精准停在 `let g_lockTextPickerIndex = -1;` 声明之前并保之:
# openDiscoveryModal(4963)/closeDiscoveryModal(5004)/renderEntityList(5066) 仍引用该声明
src = cut(
    "    function ensureLockTextEntities() {",
    "    let g_lockTextPickerIndex = -1;",
    "")

# W. 删 openLockTextEntityPicker/renderLockTextPreview/saveLockTextConfig (整段)
src = cut(
    "    function openLockTextEntityPicker(index) {",
    "    function testHaConnection() {",
    "")

# W2. addEntityById(keep) 的 lockText 分支调用已删的 renderLockTextConfig -> 复位分支
src = exact(1, """      if (g_lockTextPickerIndex >= 0) {
        g_lockText[g_lockTextPickerIndex].entity_id = ent.entity_id;
        g_lockTextPickerIndex = -1;
        closeDiscoveryModal();
        renderLockTextConfig();
        return;
      }""",
"""      if (g_lockTextPickerIndex >= 0) {
        // 锁屏文字编辑已随裁剪移除(openDiscoveryModal/closeDiscoveryModal 会写回 -1)
        g_lockTextPickerIndex = -1;
        closeDiscoveryModal();
        return;
      }""")

# X. 开关配置(fn)整删: _applySwitchConfig..saveSwitchConfig
# 端 marker 停在 `let _cachedSysSettings = {};`(5649) 前并保之: renderCards(5297) 引用
src = cut(
    "    function _applySwitchConfig(switchs) {",
    "    let _cachedSysSettings = {};",
    "")

# X2. 锁屏背景/上传/样式对: g_selectedLockBgImage 声明..loadHardwareSettings 前 整删
src = cut(
    "    let g_selectedLockBgImage = '';",
    "    function loadHardwareSettings() {",
    "")

# Z. loadHardwareSettings -> /api/backlight (+setBrightnessNow 新增)
src = cut(
    "    function loadHardwareSettings() {",
    "    function refreshDefaultPageDropdowns() {",
    """    function loadHardwareSettings() {
      fetch('/api/backlight', { cache: 'no-store' })
        .then(res => res.json())
        .then(data => {
          if (data.duty === undefined) return;
          const rng = document.getElementById('rngBrightness');
          if (rng) rng.value = data.duty;
          const txt = document.getElementById('txtBrightness');
          if (txt) txt.innerText = data.duty + '%';
        }).catch(e => console.log('loadHardwareSettings err:', e));
    }

    function setBrightnessNow() {
      const rng = document.getElementById('rngBrightness');
      if (!rng) return;
      const duty = parseInt(rng.value) || 80;
      fetch('/api/backlight', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ duty: duty })
      }).then(res => res.json()).then(() => showToast('已设为 ' + duty + '% 亮度')).catch(() => {});
    }

""")

# AA-1. refreshDefaultPageDropdowns..setAsDefaultPage -> 空实现
# (原有中间夹着的 confirmUninstallCustom #1(5872) 一并删除)
src = cut(
    "    function refreshDefaultPageDropdowns() {",
    "    function setAsDefaultPage(type, entityId, displayName) {",
    "    function refreshDefaultPageDropdowns() {} // 无默认页概念: 下拉/默认页不影响屏上排序\n\n")

# AA-2. setAsDefaultPage -> 轻提示 (renderCards 5308 内嵌 ★ 设为默认页 按钮仍会调用)
src = cut(
    "    function setAsDefaultPage(type, entityId, displayName) {",
    "    function onDefaultPageSelectChange(val) {",
    "    function setAsDefaultPage() { showToast('对讲机无独立默认页概念,卡片按顺序在 Dashboard 屏展示'); }\n\n")

# AA-3. onDefaultPageSelectChange -> 空实现 (顺带删掉 g_selectedLockStyle/Fps 全局)
src = cut(
    "    function onDefaultPageSelectChange(val) {",
    "    function selectLockStyle(styleIdx) {",
    "    function onDefaultPageSelectChange() {}\n\n")

# AB. selectLockStyle..saveHardwareSettings(锁屏样式/文本色/预览) 整删
src = cut(
    "    function selectLockStyle(styleIdx) {",
    "    function saveHardwareSettings() {",
    "")

# AD. saveHardwareSettings -> 亮度即存
src = cut(
    "    function saveHardwareSettings() {",
    "    function setScreenPower(state) {",
    "    function saveHardwareSettings() { setBrightnessNow(); }\n\n")

# AE. setScreenPower -> /api/screen
src = cut(
    "    function setScreenPower(state) {",
    "    function hkAction(op) {",
    """    function setScreenPower(state) {
      fetch('/api/screen', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ on: state ? 1 : 0 })
      }).then(r => r.json()).then(() => {
        showToast(state ? '☀️ 屏幕已唤醒' : '🌙 屏幕已熄灭');
      }).catch(e => showToast('操作失败: ' + e, true));
    }

""")

# AF. hkAction 删 (端 marker 停在 `let _modalConfirmCallback = null;` 前并保之:
#      showModalConfirm/onCustomModalConfirm/closeCustomModal 仍引用该声明)
src = cut(
    "    function hkAction(op) {",
    "    let _modalConfirmCallback = null;",
    "")

# AG. aiotAction 删 + confirmReboot 改写
src = cut(
    "    function aiotAction(op) {",
    "    function confirmFactoryReset() {",
    """    function confirmReboot() {
      showModalConfirm(
        '重启系统',
        '确定要重启对讲机吗？\\n（RAM 启动模式:重启后回到内存系统,不写入 SPI Flash）',
        () => {
          showToast('🔄 正在重启设备...');
          fetch('/api/act', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ op: 'reboot' })
          }).catch(() => {});
        },
        true,
        '🔄'
      );
    }

""")

# AH. factoryReset / uninstall / cloud状态 / refreshStates 整删
src = cut(
    "    function confirmFactoryReset() {",
    "    function escapeHtml(s) {",
    "")

# AI. terminal + escapeHtml 整删
src = cut(
    "    function escapeHtml(s) {",
    "    function checkSystemUpdate() {",
    "")

# AJ. OTA 3 函数整删
src = cut(
    "    function checkSystemUpdate() {",
    "    async function fetchAppVersion() {",
    "")

# AK. fetchAppVersion -> /api/version
src = cut(
    "    async function fetchAppVersion() {",
    "    // --- Full Backup & Restore Logic ---",
    """    async function fetchAppVersion() {
      try {
        const res = await fetch('/api/version', { cache: 'no-store' });
        const data = await res.json();
        if (data && data.version) {
          const v = data.version;
          const b1 = document.getElementById('appVersionBadge');
          if (b1) b1.textContent = v;
          const b3 = document.getElementById('statAppVersion');
          if (b3) b3.textContent = v;
          const b4 = document.getElementById('footerVersion');
          if (b4) b4.textContent = v;
        }
      } catch (e) {}
    }

""")

# AL. 备份整段 + saveCardsConfig 依赖区整删
src = cut(
    "    // --- Full Backup & Restore Logic ---",
    "    async function initApp() {",
    "")

# AM. initApp 改写
src = cut(
    "    async function initApp() {",
    "    function scheduleStatsPoll() {",
    """    async function initApp() {
      try {
        // bg-image picker: 委托点击 + 悬停大预览,点击外部关闭
        document.addEventListener('click', (e) => {
          const picker = document.getElementById('entityBgImagePicker');
          if (picker && picker.contains(e.target)) { onBgImageRowClick(e); return; }
          document.querySelectorAll('.bgdd-list').forEach(l => l.style.display = 'none');
        });
        const bgListEl = document.getElementById('entityBgImageList');
        if (bgListEl) bgListEl.addEventListener('mouseover', onBgImageRowHover);
        fetchAppVersion();
        await loadHardwareSettings();
        await loadLayoutP0();
        await loadCards();
        await loadHaConfig();
        refreshStats();
        loadNotifyHistoryUI();
      } catch (e) {
        console.warn('initApp non-fatal error:', e);
      }
      startLiveStream();
      scheduleStatsPoll();
    }

""")

# AN. scheduleStatesPoll 删 + visibilitychange 改写
src = cut(
    "    function scheduleStatesPoll() {",
    "    let g_animFreeMb = 35.0;",
    """    document.addEventListener('visibilitychange', () => {
      if (!document.hidden) {
        refreshStats();
        if (g_activeTab === 'network') initNetworkTab();
      }
      scheduleStatsPoll();
    });

""")

# AO. 动效实验室 JS 整删 (g_animFreeMb -> </script>)。
#    注意:原始 S1E 的启动引导块(document.readyState/DOMContentLoaded/initApp())
#    也位于脚本末尾,必须在此恢复,否则嵌入的前端永不调用 initApp -> 投屏不轮询。
src = cut(
    "    let g_animFreeMb = 35.0;",
    "  </script>",
    """    if (document.readyState === 'loading') {
      document.addEventListener('DOMContentLoaded', initApp);
    } else {
      initApp();
    }
""")

# ---------------------------------------------------------------- 新增 JS(插到 </script> 前)
NETWORK_JS = """
    // -------------------------------------------------------------
    // 网络与联网 (WiFi / eth0) — 由新版 网络标签页 调用
    // -------------------------------------------------------------
    async function initNetworkTab() {
      try {
        await Promise.all([wifiLoad(), ethReload()]);
      } catch (e) {}
    }

    async function wifiLoad() {
      const st = document.getElementById('netWifiState');
      try {
        const s = await (await fetch('/api/wifi/status', { cache: 'no-store' })).json();
        if (st) st.textContent = s.status || '未连接';
      } catch (e) { if (st) st.textContent = '读取失败'; }
    }

    async function wifiScan() {
      const list = document.getElementById('netWifiList');
      if (!list) return;
      list.innerHTML = '<div style="font-size:12px;color:#94a3b8;">扫描中...</div>';
      try {
        const text = await (await fetch('/api/wifi/scan', { cache: 'no-store' })).text();
        const lines = text.split('\\n').map(l => l.trim()).filter(Boolean);
        if (lines.length === 0) { list.innerHTML = '<div style="font-size:12px;color:#94a3b8;">未发现 WiFi 网络</div>'; return; }
        const chips = lines.map(l => {
          const esc = l.replace(/</g, '&lt;');
          const ssid = l.split(' ')[0].replace(/[&]/g, '');
          return '<div style="display:flex;justify-content:space-between;align-items:center;padding:6px 10px;background:rgba(15,23,42,0.5);border:1px solid rgba(255,255,255,0.06);border-radius:8px;margin-bottom:6px;font-size:13px;color:#cbd5e1;">' +
            '<span style="overflow:hidden;text-overflow:ellipsis;">' + esc + '</span>' +
            '<button class="btn-secondary" style="padding:3px 10px;font-size:12px;margin-left:8px;" onclick="useWifiSsid(' + "'" + ssid.replace(/'/g, '') + "'" + ')">连接</button>' +
            '</div>';
        });
        list.innerHTML = chips.join('');
      } catch (e) { list.innerHTML = '<div style="font-size:12px;color:#ef4444;">扫描失败</div>'; }
    }

    function useWifiSsid(ssid) {
      const inp = document.getElementById('netWifiSsid');
      if (inp) inp.value = ssid;
      showToast('已填入 ' + ssid + ',输入密码后点「连接」');
    }

    async function wifiSave() {
      const ssid = document.getElementById('netWifiSsid').value.trim();
      const psk = document.getElementById('netWifiPsk').value.trim();
      if (!ssid) { showToast('请输入 WiFi 名称 (SSID)', true); return; }
      try {
        const r = await (await fetch('/api/wifi/connect', {
          method: 'POST', headers: { 'Content-Type': 'application/json' },
          body: JSON.stringify({ ssid: ssid, psk: psk })
        })).json();
        showToast(r.ok ? '📶 已发起连接,约 10 秒后生效' : ('连接失败: ' + (r.msg || '未知错误')));
        setTimeout(wifiLoad, 8000);
      } catch (e) { showToast('请求失败: ' + e, true); }
    }

    async function ethReload() {
      const st = document.getElementById('netEthState');
      try {
        const s = await (await fetch('/api/eth/status', { cache: 'no-store' })).json();
        if (st) st.textContent = s.status || '--';
        const d = await (await fetch('/api/eth/cfg', { cache: 'no-store' })).json();
        const eip = document.getElementById('netEthIp'), emask = document.getElementById('netEthMask'),
              egw = document.getElementById('netEthGw'), edns = document.getElementById('netEthDns');
        if (eip) eip.value = d.ip || ''; if (emask) emask.value = d.mask || '';
        if (egw) egw.value = d.gw || ''; if (edns) edns.value = d.dns || '';
        const r = document.querySelector('input[name=netEthMode][value=' + (d.dhcp ? 1 : 0) + ']');
        if (r) r.checked = true;
      } catch (e) { if (st) st.textContent = '读取失败'; }
    }

    async function ethSave() {
      const mode = document.querySelector('input[name=netEthMode]:checked');
      const b = { dhcp: (mode && mode.value === '0') ? 0 : 1 };
      if (!b.dhcp) {
        b.ip = document.getElementById('netEthIp').value.trim();
        b.mask = document.getElementById('netEthMask').value.trim();
        b.gw = document.getElementById('netEthGw').value.trim();
        b.dns = document.getElementById('netEthDns').value.trim();
      }
      try {
        const r = await (await fetch('/api/eth/cfg', {
          method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(b)
        })).json();
        showToast((r.ok === undefined || r.ok) ? '✅ 以太网配置已应用' : ('应用失败: ' + (r.msg || '')));
        setTimeout(ethReload, 2500);
      } catch (e) { showToast('请求失败: ' + e, true); }
    }

"""

src = src.replace("  </script>", NETWORK_JS + "  </script>", 1)

# ---------------------------------------------------------------- LOGICAL: 编辑器 + 首页预览 480×480 方屏 → 1024×600 横屏比例
# 设备屏 1024×600(lvgl ANYKA LCD);显示设计像素统一用 480×281 = 设备等比(480*600/1024=281.25)。
# 所有编辑坐标(cellH/网格叠加/组件矩形)与首页投屏容器随之变横屏,消除"方形画布"观感。

# 1. 首页实时投屏容器:方形 → 1024:600 横屏
src = exact(1, ".screen-container { width: 480px; height: 480px;",
            ".screen-container { width: 480px; height: 281px;")
# 2. 专属投屏画框(除 setScreencastScale 动态尺寸外,初始即横屏)
src = exact(1, ".s1e-frame {\n      width: 480px; height: 480px;",
            ".s1e-frame {\n      width: 480px; height: 281px;")
# 3. 布局编辑器画布:square → 横屏
src = exact(1, ".editor-canvas { width: 480px; height: 480px;",
            ".editor-canvas { width: 480px; height: 281px;")
# 4. 移动端媒体查询:编辑器画布同比例;首页投屏 aspect 由正方形改 1024/600
src = exact(1, ".editor-canvas { width: 480px !important; height: 480px !important; flex: 0 0 480px; }",
            ".editor-canvas { width: 480px !important; height: 281px !important; flex: 0 0 480px; }")
src = exact(1, ".screen-container { width: 100% !important; max-width: 440px !important; height: auto !important; aspect-ratio: 1/1 !important;",
            ".screen-container { width: 100% !important; max-width: 440px !important; height: auto !important; aspect-ratio: 1024/600 !important;")
# 5. 编辑器标题文案
src = exact(1, "📱 首页 480×480 物理画布 (多屏网格编排)",
            "📱 首页 1024×600 横屏画布 (多屏网格编排)")
# 6. 编辑器背景截图层 + 网格叠加层:480×480 → 480×281
src = exact(1, 'width:480px;height:480px;border-radius:18px;object-fit:cover;',
            'width:480px;height:281px;border-radius:18px;object-fit:cover;')
src = exact(1, '<canvas id="gridOverlay" width="480" height="480" style="position:absolute;left:0;top:0;width:480px;height:480px;',
            '<canvas id="gridOverlay" width="480" height="281" style="position:absolute;left:0;top:0;width:480px;height:281px;')
# 7. 网格数学:纵向基准 480 → 281(横向 480 不变 → 横屏格子)
src = exact(1, "const cellH = (480 - 24 - (rows - 1) * 12) / rows;",
            "const cellH = (281 - 24 - (rows - 1) * 12) / rows;")
# 8. 网格叠加绘制:纵向边界 480 → 281
src = exact(1, "ctx.clearRect(0, 0, 480, 480);", "ctx.clearRect(0, 0, 480, 281);")
src = exact(1, "ctx.moveTo(x, 0); ctx.lineTo(x, 480);", "ctx.moveTo(x, 0); ctx.lineTo(x, 281);")
# 9. sendTouch: 设备坐标 1024×600 原生直通 —— 去掉 CS 引入的 (1024/480) 二次缩放
#    (attachTouchController 的 getCoords 已按 rect.width 反算设备坐标, 再乘就是双重放大)
src = exact(1, "      const sx = v => Math.round(v * (1024 / 480));\n      const sy = v => Math.round(v * (600 / 480));",
            "      const sx = v => Math.round(v); // 设备坐标 1024×600 原生, 不再缩放\n      const sy = v => Math.round(v);")
# 10. 上滑返回首页:480 方屏中心手势 → 1024×600 设备坐标(屏底中 → 屏中上)
src = exact(1, "sendTouch(240, 460, 240, 180);", "sendTouch(512, 540, 512, 160);")

# ---------------------------------------------------------------- 输出 + 校验
assert src.count("</html>") == 1
assert src.count("cgi-bin") == 0, f"残留 cgi-bin: {src.count('cgi-bin')}"
# 不允许出现的后端旧概念
for bad in ["raw_fb", "inject_touch", "open_lockscreen", "open_settings", "safe_factory_reset",
            "uninstall_custom", "exec_cmd", "save_cards", "get_notify_history", "anim_cmd"]:
    assert bad not in src, f"残留旧概念: {bad}"

# 已裁剪功能的关键标识符不得残留
for gone in ["openAnimLabModal", "notifyTitleInput", "notifyStyleSelect", "selDefaultPage", "livePowerText",
             "overviewRelaysList", "tempAlarmBanner", "saveSwitchConfig", "animLabModal", "refreshBackupOverview",
             "copyHaIntegrationYaml", "syncHaEntitiesNow", "updateCloudStatus", "refreshStates",
             "updateLockStyleUI", "setLockFps", "selectLockStyle", "renderLockTextConfig", "loadFlightRecorder",
             "initTerminal", "checkTelnetStatus", "execQuickCmd", "openLockTextEntityPicker", "initLockBgOptions",
             "lockTextPreview", "tail -f",
             # 物理继电器(S1E relay_1/2/3)2026-09-18 全量移除:输出不得残留任何继电器标识符。
             "g_relayNames", "g_relayIcons", "g_relayStates", "g_relayOrder", "renderOverviewRelays",
             "normalizeRelayOrder", "deriveRelayOrder", "syncRelayIdxButtons", "setEntityRelayIdx",
             "renderSortableRelaysList", "selectedRelaysComp", "moveRelayOrder", "relaysOrderGroup",
             "entityRelayGroup", "relay-idx-btn", "relay_idx", "relay_1", "relay_2", "relay_3",
             "switch.s1e_relay", "物理继电器"]:
    assert gone not in src, f"残留已裁剪标识符: {gone}"

# 必须保留的标识符
for keep in ["initNetworkTab", "tab-network", "loadNotifyHistoryUI", "scheduleStatsPoll",
             "_modalConfirmCallback", "g_layoutP0", "g_lockTextPickerIndex", "_cachedSysSettings",
             "loadCards", "saveCardsConfig", "/api/backlight", "/api/records", "/api/version",
             "setBrightnessNow", "setScreenPower"]:
    assert keep in src, f"丢失保留标识符: {keep}"

# HTML div 平衡校验(<script> 之前的正文;JS 里的模板串不参与)
_script_idx = src.find("<script>")
assert _script_idx > 0
_html = src[:_script_idx]
_open = _html.count("<div")
_close = _html.count("</div>")
assert _open == _close, f"HTML div 不平衡: open={_open} close={_close}"

open(DST, "w", encoding="utf-8").write(src)
print("OK WROTE", DST, len(src), "chars /", src.count("\n") + 1, "lines")
print(f"  html div: open={_open} close={_close} 平衡")