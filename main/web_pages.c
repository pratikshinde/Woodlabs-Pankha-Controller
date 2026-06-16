/*
 * web_pages.c — HTML page generators (3 pages: Dashboard, Test, Settings)
 * All forms use AJAX with toast notifications — no page redirects.
 */
#include "web_pages.h"
#include "web_assets.h"
#include <stdio.h>
#include "esp_timer.h"
#include "esp_app_desc.h"

/* ======================== HELPER: Send page header ======================== */

static void send_page_start(httpd_req_t *req, const char *title)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_sendstr_chunk(req, "<!DOCTYPE html><html lang='en'><head>"
        "<meta charset='UTF-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>");
    char buf[80];
    snprintf(buf, sizeof(buf), "<title>%s</title>", title);
    httpd_resp_sendstr_chunk(req, buf);
    httpd_resp_sendstr_chunk(req, WEB_CSS);
    httpd_resp_sendstr_chunk(req, WEB_SCRIPT);
    httpd_resp_sendstr_chunk(req, WEB_BODY_OPEN);
}

static void send_page_end(httpd_req_t *req)
{
    const esp_app_desc_t *app_desc = esp_app_get_description();
    char footer[256];
    snprintf(footer, sizeof(footer),
        "</main><footer>"
        "TVM Pankha Controller | v%s | %s %s"
        "</footer></body></html>",
        app_desc->version, app_desc->date, app_desc->time);
    
    httpd_resp_sendstr_chunk(req, footer);
    httpd_resp_sendstr_chunk(req, NULL);
}

/* ======================== DASHBOARD PAGE ======================== */

void web_send_dashboard_page(httpd_req_t *req, pankha_ctx_t *ctx)
{
    send_page_start(req, "Dashboard - TVM Pankha");
    char buf[256];

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);
    pankha_state_t state = ctx->state;
    bool cfg = ctx->config_mode;
    int spd = ctx->current_speed;
    int timer_h = ctx->auto_off_hours;
    int64_t timer_start = ctx->auto_off_start_us;

    /* Snapshot speed profiles for display */
    speed_profile_t sp[3];
    for (int i = 0; i < 3; i++) sp[i] = ctx->settings.speeds[i];
    xSemaphoreGive(ctx->mutex);

    /* Timer remaining */
    int64_t timer_rem_s = 0;
    if (timer_h > 0 && timer_start > 0) {
        timer_rem_s = (timer_h * 3600) - ((esp_timer_get_time() - timer_start) / 1000000);
        if (timer_rem_s < 0) timer_rem_s = 0;
    }

    /* Status card */
    httpd_resp_sendstr_chunk(req, "<div class='card'><h2>System Status</h2>");
    snprintf(buf, sizeof(buf),
        "<div style='display:flex;align-items:center;gap:.8rem;flex-wrap:wrap'>"
        "<button class='power-toggle %s' id='powerBtn' onclick='togglePower()' title='Click to toggle power'>"
        "<span class='dot'></span>%s</button>",
        (state == PANKHA_STATE_OFF) ? "off" : "on",
        (state == PANKHA_STATE_OFF) ? "OFF" :
        (state == PANKHA_STATE_BALANCE) ? "BALANCE" : "ON");
    httpd_resp_sendstr_chunk(req, buf);
    if (cfg) httpd_resp_sendstr_chunk(req, "<span class='badge badge-cfg'>CONFIG MODE</span>");
    httpd_resp_sendstr_chunk(req, "<div id='errBanner' class='error-banner'>&#9888; Clutch Error</div>");
    httpd_resp_sendstr_chunk(req, "</div>");

    /* Status details */
    httpd_resp_sendstr_chunk(req, "<div class='status-row'>");
    snprintf(buf, sizeof(buf),
        "<div class='status-item'><span>Speed:</span><strong id='speedLabel'>Profile %d</strong></div>", spd);
    httpd_resp_sendstr_chunk(req, buf);
    if (timer_h > 0) {
        int rem_h = (int)(timer_rem_s / 3600);
        int rem_m = (int)((timer_rem_s % 3600) / 60);
        snprintf(buf, sizeof(buf),
            "<div class='status-item'><span>Timer:</span><strong id='timerLabel'>%dh (%dh%02dm left)</strong></div>",
            timer_h, rem_h, rem_m);
    } else {
        snprintf(buf, sizeof(buf),
            "<div class='status-item'><span>Timer:</span><strong id='timerLabel'>OFF</strong></div>");
    }
    httpd_resp_sendstr_chunk(req, buf);
    httpd_resp_sendstr_chunk(req, "</div></div>");

    /* Speed selection card */
    httpd_resp_sendstr_chunk(req, "<div class='card'><h2>Speed Profile</h2>"
        "<div class='speed-grid'>");

    for (int i = 0; i < 3; i++) {
        snprintf(buf, sizeof(buf),
            "<button class='speed-btn%s' onclick='selSpd(%d)' id='sbtn%d'>"
            "<div class='spd-num'>%d</div>"
            "<div class='spd-detail'>P:%lums R:%lums</div>"
            "<div class='spd-detail'>Min:%.0f%% Max:%.0f%%</div>"
            "</button>",
            (spd == i + 1) ? " active" : "", i + 1, i + 1, i + 1,
            (unsigned long)sp[i].pull_ms, (unsigned long)sp[i].release_ms,
            sp[i].min_amp_pct, sp[i].max_amp_pct);
        httpd_resp_sendstr_chunk(req, buf);
    }
    httpd_resp_sendstr_chunk(req, "</div></div>"); /* close status-row + card */
    
    /* Timer selection card */
    httpd_resp_sendstr_chunk(req, "<div class='card'><h2>Auto-Off Timer</h2><div class='timer-grid'>");
    int t_options[] = {3, 6, 9, 12, 0};
    for (int i = 0; i < 5; i++) {
        int h = t_options[i];
        snprintf(buf, sizeof(buf),
            "<button class='speed-btn%s' onclick='selTimer(%d)' id='tbtn%d'>%s</button>",
            (timer_h == h) ? " active" : "", h, h, (h == 0) ? "OFF" : (h == 3) ? "3h" : (h == 6) ? "6h" : (h == 9) ? "9h" : "12h");
        httpd_resp_sendstr_chunk(req, buf);
    }
    httpd_resp_sendstr_chunk(req, "</div></div>");


    /* JavaScript */
    httpd_resp_sendstr_chunk(req,
        "<script>"
        "function updateUI(d){"
        "  document.getElementById('speedLabel').textContent='Profile '+d.speed;"
        "  var t=document.getElementById('timerLabel');"
        "  if(d.timerH>0){"
        "    var h=Math.floor(d.timerRem/3600);var m=Math.floor((d.timerRem%3600)/60);"
        "    t.textContent=d.timerH+'h ('+h+'h'+(m<10?'0':'')+m+'m left)';"
        "  }else{t.textContent='OFF';}"
        "  var btn=document.getElementById('powerBtn');"
        "  if(d.state==='OFF'){btn.className='power-toggle off';btn.innerHTML=\"<span class='dot'></span>OFF\";}"
        "  else if(d.state==='BALANCE'){btn.className='power-toggle on';btn.innerHTML=\"<span class='dot'></span>BALANCE\";}"
        "  else{btn.className='power-toggle on';btn.innerHTML=\"<span class='dot'></span>ON\";}"
        "  document.querySelectorAll('.speed-btn').forEach(function(b,i){"
        "    if(b.id==='sbtn'+d.speed)b.classList.add('active'); else if(b.id.startsWith('sbtn')) b.classList.remove('active');"
        "  });"
        "  document.querySelectorAll('.timer-grid .speed-btn').forEach(function(b){"
        "    if(b.id==='tbtn'+d.timerH)b.classList.add('active'); else b.classList.remove('active');"
        "  });"
        "  document.getElementById('errBanner').style.display = d.dacErr ? 'inline-flex' : 'none';"
        "}"
        "function pollStatus(){"
        "  fetch('/getstatus').then(function(r){return r.json();}).then(updateUI).catch(function(){});"
        "}"
        "setInterval(pollStatus, 2000);"
        "function selSpd(n){"
        "  fetch('/setspeed?speed='+n).then(function(r){return r.json();}).then(updateUI)"
        "    .catch(function(e){toast('Failed: '+e.message,0);});"
        "}"
        "function selTimer(h){"
        "  fetch('/settimer?hours='+h).then(function(r){return r.json();}).then(function(){"
        "    pollStatus();"
        "    toast(h===0?'Timer disabled':'Timer set to '+h+'h',1);"
        "  }).catch(function(e){toast('Failed: '+e.message,0);});"
        "}"
        "function togglePower(){"
        "  var btn=document.getElementById('powerBtn'); btn.disabled=true;"
        "  fetch('/powertoggle').then(function(r){return r.json();}).then(function(d){"
        "    btn.disabled=false; updateUI(d);"
        "  }).catch(function(e){btn.disabled=false;toast('Error: '+e.message,0);});"
        "}"
        "</script>");

    send_page_end(req);
}


/* ======================== TEST PAGE ======================== */

void web_send_test_page(httpd_req_t *req, pankha_ctx_t *ctx)
{
    send_page_start(req, "Test - TVM Pankha");
    char buf[256];

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);
    bool cfg = ctx->config_mode;
    int cycles = ctx->settings.num_test_cycles;
    bool running = ctx->test_running;
    int cur_cycle = ctx->current_cycle;
    xSemaphoreGive(ctx->mutex);

    httpd_resp_sendstr_chunk(req, "<div class='card'><h2>&#9654; Test Controls</h2>");

    if (!cfg) {
        httpd_resp_sendstr_chunk(req,
            "<p style='color:var(--danger);margin-bottom:.8rem'>"
            "&#9888; Device must be in <strong>Configuration Mode</strong> to run tests. "
            "Press the hardware mode button to switch.</p>");
    }

    /* Test form */
    httpd_resp_sendstr_chunk(req,
        "<div style='display:flex;align-items:center;gap:1rem;flex-wrap:wrap'>"
        "<div class='fg' style='margin-bottom:0'>"
        "<label>Cycles</label>");
    snprintf(buf, sizeof(buf),
        "<input type='number' id='tcycles' value='%d' min='1' max='20' "
        "style='width:80px;padding:.5rem'>"
        "</div>", cycles);
    httpd_resp_sendstr_chunk(req, buf);
    snprintf(buf, sizeof(buf),
        "<button class='btn btn-p' id='startBtn' onclick='startTest()' %s>"
        "&#9654; Start Test</button></div>",
        cfg ? "" : "disabled");
    httpd_resp_sendstr_chunk(req, buf);

    /* Progress area */
    httpd_resp_sendstr_chunk(req,
        "<div id='progArea' style='margin-top:1rem;display:none'>"
        "<div class='status-row'>"
        "<div class='status-item'><span>Progress:</span>"
        "<strong id='progText'>0/0</strong></div></div>"
        "<div class='progress'><div class='progress-bar' id='progBar'></div></div>"
        "</div>");

    httpd_resp_sendstr_chunk(req, "</div>");

    /* Back button */
    httpd_resp_sendstr_chunk(req,
        "<div class='actions'>"
        "<a href='/' class='btn btn-o'>&#8592; Dashboard</a>"
        "</div>");

    /* JavaScript for test control */
    httpd_resp_sendstr_chunk(req,
        "<script>"
        "var pollId=null;"
        "function startTest(){"
        "  var c=document.getElementById('tcycles').value;"
        "  document.getElementById('startBtn').disabled=true;"
        "  document.getElementById('progArea').style.display='block';"
        "  fetch('/testnow?cycles='+c).then(function(r){return r.text();})"
        "    .then(function(){toast('Test started',1);pollId=setInterval(pollStatus,500);})"
        "    .catch(function(e){toast('Failed: '+e.message,0);"
        "      document.getElementById('startBtn').disabled=false;});"
        "}"
        "function pollStatus(){"
        "  fetch('/teststatus').then(function(r){return r.json();})"
        "    .then(function(d){"
        "      document.getElementById('progText').textContent=d.currentCycle+'/'+d.totalCycles;"
        "      var pct=d.totalCycles>0?Math.round(d.currentCycle/d.totalCycles*100):0;"
        "      document.getElementById('progBar').style.width=pct+'%';"
        "      if(!d.running){"
        "        clearInterval(pollId);pollId=null;"
        "        document.getElementById('startBtn').disabled=false;"
        "        toast('Test complete',1);"
        "      }"
        "    }).catch(function(){});"
        "}"
        "</script>");

    /* Auto-start polling if test already running */
    if (running) {
        snprintf(buf, sizeof(buf),
            "<script>document.getElementById('progArea').style.display='block';"
            "document.getElementById('startBtn').disabled=true;"
            "document.getElementById('progText').textContent='%d/%d';"
            "pollId=setInterval(pollStatus,500);</script>", cur_cycle, cycles);
        httpd_resp_sendstr_chunk(req, buf);
    }

    send_page_end(req);
}

/* ======================== SETTINGS PAGE ======================== */

void web_send_settings_page(httpd_req_t *req, pankha_ctx_t *ctx)
{
    send_page_start(req, "Settings - TVM Pankha");
    char buf[256];

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);
    speed_profile_t sp[3];
    for (int i = 0; i < 3; i++) sp[i] = ctx->settings.speeds[i];
    int cycles    = ctx->settings.num_test_cycles;
    bool cfg      = ctx->config_mode;
    bool running  = ctx->test_running;
    int cur_cycle = ctx->current_cycle;
    xSemaphoreGive(ctx->mutex);

    /* ---- Outer tab bar: Test | Speed Profiles ---- */
    httpd_resp_sendstr_chunk(req,
        "<div class='card'>"
        "<div class='tab-bar'>"
        "<button class='tab active' id='outerTab0' onclick='outerTab(0)'>&#9654; Test</button>"
        "<button class='tab' id='outerTab1' onclick='outerTab(1)'>&#9881; Speed Profiles</button>"
        "</div>");

    /* ======== TAB 0: TEST ======== */
    httpd_resp_sendstr_chunk(req,
        "<div class='tab-content active' id='outerContent0'>");

    if (!cfg) {
        httpd_resp_sendstr_chunk(req,
            "<p style='color:var(--danger);margin-bottom:.8rem'>"
            "&#9888; Device must be in <strong>Configuration Mode</strong> to run tests. "
            "Press the hardware mode button to switch.</p>");
    }

    /* ---- Section 1: Amplitude (Save & Apply immediately) ---- */
    httpd_resp_sendstr_chunk(req,
        "<p style='color:var(--muted);font-size:.78rem;margin-bottom:.5rem;letter-spacing:.3px'>"
        "AMPLITUDE &nbsp;&mdash;&nbsp; changes apply immediately to running waveform</p>"
        "<div class='form-grid'>");

    /* Min Amplitude */
    snprintf(buf, sizeof(buf),
        "<div class='fg'><label>Min Amplitude</label><div class='iw'>"
        "<input type='number' step='0.1' min='5' max='100' id='t_min' value='%.1f'>"
        "<span class='suffix'>%%</span></div></div>",
        sp[0].min_amp_pct);
    httpd_resp_sendstr_chunk(req, buf);

    /* Max Amplitude */
    snprintf(buf, sizeof(buf),
        "<div class='fg'><label>Max Amplitude</label><div class='iw'>"
        "<input type='number' step='0.1' min='5' max='100' id='t_max' value='%.1f'>"
        "<span class='suffix'>%%</span></div></div>",
        sp[0].max_amp_pct);
    httpd_resp_sendstr_chunk(req, buf);

    httpd_resp_sendstr_chunk(req, "</div>"); /* close amplitude form-grid */

    snprintf(buf, sizeof(buf),
        "<div class='actions' style='margin-top:.5rem;margin-bottom:1rem'>"
        "<button class='btn btn-s' id='ampSaveBtn' onclick='saveAmplitude()' %s>"
        "&#9889; Save &amp; Apply Amplitude</button>"
        "</div>",
        cfg ? "" : "disabled");
    httpd_resp_sendstr_chunk(req, buf);

    /* divider */
    httpd_resp_sendstr_chunk(req,
        "<div style='border-top:1px solid var(--border);margin:.4rem 0 .8rem'></div>"
        "<p style='color:var(--muted);font-size:.78rem;margin-bottom:.5rem;letter-spacing:.3px'>"
        "TEST EXECUTION</p>"
        "<div class='form-grid'>");

    /* Pull Time */
    snprintf(buf, sizeof(buf),
        "<div class='fg'><label>Pull Time</label><div class='iw'>"
        "<input type='number' step='1' min='10' max='5000' id='t_pull' value='%lu'>"
        "<span class='suffix'>ms</span></div></div>",
        (unsigned long)sp[0].pull_ms);
    httpd_resp_sendstr_chunk(req, buf);

    /* Release Time */
    snprintf(buf, sizeof(buf),
        "<div class='fg'><label>Release Time</label><div class='iw'>"
        "<input type='number' step='1' min='10' max='5000' id='t_rel' value='%lu'>"
        "<span class='suffix'>ms</span></div></div>",
        (unsigned long)sp[0].release_ms);
    httpd_resp_sendstr_chunk(req, buf);

    /* Number of Cycles */
    snprintf(buf, sizeof(buf),
        "<div class='fg'><label>Number of Cycles</label><div class='iw'>"
        "<input type='number' step='1' min='1' max='20' id='t_cycles' value='%d'>"
        "<span class='suffix'></span></div></div>", cycles);
    httpd_resp_sendstr_chunk(req, buf);

    httpd_resp_sendstr_chunk(req, "</div>"); /* close execution form-grid */

    /* Progress area */
    httpd_resp_sendstr_chunk(req,
        "<div id='tprogArea' style='margin-top:1rem;display:none'>"
        "<div class='status-row'>"
        "<div class='status-item'><span>Progress:</span>"
        "<strong id='tprogText'>0/0</strong></div></div>"
        "<div class='progress'><div class='progress-bar' id='tprogBar'></div></div>"
        "</div>");

    snprintf(buf, sizeof(buf),
        "<div class='actions' style='margin-top:.8rem'>"
        "<button class='btn btn-p' id='testStartBtn' onclick='runTest()' %s>"
        "&#9654; Run Test</button>"
        "</div>",
        cfg ? "" : "disabled");
    httpd_resp_sendstr_chunk(req, buf);

    httpd_resp_sendstr_chunk(req, "</div>"); /* close outerContent0 */

    /* ======== TAB 1: SPEED PROFILES ======== */
    httpd_resp_sendstr_chunk(req,
        "<div class='tab-content' id='outerContent1'>"
        "<div class='tab-bar'>"
        "<button class='tab active' onclick='switchTab(0)'>Speed 1</button>"
        "<button class='tab' onclick='switchTab(1)'>Speed 2</button>"
        "<button class='tab' onclick='switchTab(2)'>Speed 3</button>"
        "</div>");

    const char *pfx[] = {"s1", "s2", "s3"};
    for (int i = 0; i < 3; i++) {
        snprintf(buf, sizeof(buf),
            "<div class='tab-content%s' id='tab%d'>", i == 0 ? " active" : "", i);
        httpd_resp_sendstr_chunk(req, buf);

        httpd_resp_sendstr_chunk(req, "<div class='form-grid'>");

        snprintf(buf, sizeof(buf),
            "<div class='fg'><label>Min Amplitude</label><div class='iw'>"
            "<input type='number' step='0.1' min='5' max='100' id='%s_min' value='%.1f'>"
            "<span class='suffix'>%%</span></div></div>",
            pfx[i], sp[i].min_amp_pct);
        httpd_resp_sendstr_chunk(req, buf);

        snprintf(buf, sizeof(buf),
            "<div class='fg'><label>Max Amplitude</label><div class='iw'>"
            "<input type='number' step='0.1' min='5' max='100' id='%s_max' value='%.1f'>"
            "<span class='suffix'>%%</span></div></div>",
            pfx[i], sp[i].max_amp_pct);
        httpd_resp_sendstr_chunk(req, buf);

        snprintf(buf, sizeof(buf),
            "<div class='fg'><label>Pull Time</label><div class='iw'>"
            "<input type='number' step='1' min='10' max='5000' id='%s_pull' value='%lu'>"
            "<span class='suffix'>ms</span></div></div>",
            pfx[i], (unsigned long)sp[i].pull_ms);
        httpd_resp_sendstr_chunk(req, buf);

        snprintf(buf, sizeof(buf),
            "<div class='fg'><label>Release Time</label><div class='iw'>"
            "<input type='number' step='1' min='10' max='5000' id='%s_rel' value='%lu'>"
            "<span class='suffix'>ms</span></div></div>",
            pfx[i], (unsigned long)sp[i].release_ms);
        httpd_resp_sendstr_chunk(req, buf);

        httpd_resp_sendstr_chunk(req, "</div></div>"); /* close form-grid + tab-content */
    }

    httpd_resp_sendstr_chunk(req,
        "<div class='actions' style='margin-top:.8rem'>"
        "<button class='btn btn-p' onclick='saveSettings()'>&#128190; Save All</button>"
        "<a href='/' class='btn btn-o'>&#8592; Dashboard</a>"
        "</div>"
        "</div>"); /* close outerContent1 */

    httpd_resp_sendstr_chunk(req, "</div>"); /* close card */

    /* OTA Section */
    httpd_resp_sendstr_chunk(req,
        "<div class='card'><h2>&#8682; Firmware Update</h2>"
        "<div class='ota-section'>"
        "<p style='color:var(--muted);font-size:.85rem;margin-bottom:.5rem'>Upload firmware binary (.bin)</p>"
        "<div id='otaStatus' style='font-weight:bold;margin-bottom:.5rem;display:none'></div>"
        "<div class='progress' id='otaPrg' style='display:none'>"
        "<div class='progress-bar' id='otaBar'></div></div>"
        "<input type='file' id='otaFile' accept='.bin' onchange='onOtaFile()'>"
        "<div class='actions' style='margin-top:.5rem'>"
        "<button class='btn btn-o' onclick=\"document.getElementById('otaFile').click()\">Select File</button>"
        "<button class='btn btn-d' id='otaBtn' onclick='uploadOta()' style='display:none'>Upload</button>"
        "</div></div></div>");
    /* Exit Config Section */
    httpd_resp_sendstr_chunk(req,
        "<div style='margin-top:2rem;text-align:center;border-top:1px solid var(--border);padding-top:1.5rem'>"
        "<button class='btn btn-d' style='width:100%;max-width:300px' onclick='exitConfig()'>"
        "&#10006; Exit Configuration Mode</button>"
        "<p style='color:var(--muted);font-size:.75rem;margin-top:.8rem'>"
        "Switching to Run Mode will stop balancing and return to Dashboard.</p>"
        "</div>");

    /* JavaScript */
    httpd_resp_sendstr_chunk(req,
        "<script>"
        "function exitConfig(){"
        "  toast('Exiting Configuration...', 1);"
        "  fetch('/switchmode?enable=0', {method:'POST'}).then(function(r){"
        "    if(!r.ok) throw new Error('Server error: '+r.status);"
        "    window.location='/';"
        "  }).catch(function(e){"
        "    toast('Exit failed: '+e.message, 0);"
        "  });"
        "}"
        "function outerTab(n){"
        "  document.querySelectorAll('#outerTab0,#outerTab1').forEach(function(t,i){t.classList.toggle('active',i===n);});"
        "  document.getElementById('outerContent0').classList.toggle('active',n===0);"
        "  document.getElementById('outerContent1').classList.toggle('active',n===1);"
        "}"
        "function switchTab(n){"
        "  document.querySelectorAll('#outerContent1 .tab-bar .tab').forEach(function(t,i){"
        "    t.classList.toggle('active',i===n);});"
        "  document.querySelectorAll('#outerContent1 .tab-content').forEach(function(c,i){"
        "    c.classList.toggle('active',i===n);});"
        "}"
        "function saveSettings(){"
        "  var p=['s1','s2','s3'];var parts=[];"
        "  p.forEach(function(pfx){"
        "    ['min','max','pull','rel'].forEach(function(f){"
        "      var el=document.getElementById(pfx+'_'+f);"
        "      parts.push(pfx+'_'+f+'='+el.value);"
        "    });"
        "  });"
        "  var token=sessionStorage.getItem('token')||'';"
        "  fetch('/savesettings?token='+token,{method:'POST',"
        "    headers:{'Content-Type':'application/x-www-form-urlencoded'},"
        "    body:parts.join('&')})"
        "    .then(function(r){if(!r.ok)throw new Error(r.statusText);return r.text();})"
        "    .then(function(){toast('Settings saved!',1);})"
        "    .catch(function(e){toast('Save failed: '+e.message,0);});"
        "}"
        /* Amplitude Save & Apply */
        "function saveAmplitude(){"
        "  var mn=parseFloat(document.getElementById('t_min').value);"
        "  var mx=parseFloat(document.getElementById('t_max').value);"
        "  if(isNaN(mn)||isNaN(mx)||mn<5||mx>100||mx<=mn){"
        "    toast('Invalid: max must be > min',0);return;}"
        "  var btn=document.getElementById('ampSaveBtn');"
        "  btn.disabled=true;"
        "  var token=sessionStorage.getItem('token')||'';"
        "  fetch('/setamplitude?token='+token,{method:'POST',"
        "    headers:{'Content-Type':'application/x-www-form-urlencoded'},"
        "    body:'min='+mn+'&max='+mx})"
        "    .then(function(r){if(!r.ok)throw new Error(r.statusText);return r.text();})"
        "    .then(function(){toast('Amplitude applied to waveform!',1);btn.disabled=false;})"
        "    .catch(function(e){toast('Apply failed: '+e.message,0);btn.disabled=false;});"
        "}"
        /* Test tab */
        "var tpollId=null;"
        "function runTest(){"
        "  var token=sessionStorage.getItem('token')||'';"
        "  var mn=document.getElementById('t_min').value;"
        "  var mx=document.getElementById('t_max').value;"
        "  var pull=document.getElementById('t_pull').value;"
        "  var rel=document.getElementById('t_rel').value;"
        "  var c=document.getElementById('t_cycles').value;"
        "  document.getElementById('testStartBtn').disabled=true;"
        "  document.getElementById('tprogArea').style.display='block';"
        "  var q='/testnow?cycles='+c+'&min='+mn+'&max='+mx+'&pull='+pull+'&rel='+rel+'&token='+token;"
        "  fetch(q).then(function(r){return r.json();})"
        "    .then(function(d){"
        "      if(d.ok){toast('Test started',1);tpollId=setInterval(tpollStatus,500);}"
        "      else{toast('Failed to start',0);document.getElementById('testStartBtn').disabled=false;}})"
        "    .catch(function(e){toast('Error: '+e.message,0);"
        "      document.getElementById('testStartBtn').disabled=false;});"
        "}"
        "function tpollStatus(){"
        "  fetch('/teststatus').then(function(r){return r.json();})"
        "    .then(function(d){"
        "      document.getElementById('tprogText').textContent=d.currentCycle+'/'+d.totalCycles;"
        "      var pct=d.totalCycles>0?Math.round(d.currentCycle/d.totalCycles*100):0;"
        "      document.getElementById('tprogBar').style.width=pct+'%';"
        "      if(!d.running){"
        "        clearInterval(tpollId);tpollId=null;"
        "        document.getElementById('testStartBtn').disabled=false;"
        "        toast('Test complete',1);"
        "      }"
        "    }).catch(function(){});"
        "}"
        /* OTA */
        "function onOtaFile(){"
        "  var f=document.getElementById('otaFile').files[0];"
        "  if(f){document.getElementById('otaStatus').textContent=f.name;"
        "    document.getElementById('otaStatus').style.display='block';"
        "    document.getElementById('otaBtn').style.display='inline-flex';}"
        "}"
        "function uploadOta(){"
        "  var f=document.getElementById('otaFile').files[0];if(!f)return;"
        "  var btn=document.getElementById('otaBtn');"
        "  var s=document.getElementById('otaStatus');"
        "  var bar=document.getElementById('otaBar');"
        "  document.getElementById('otaPrg').style.display='block';"
        "  btn.disabled=true;btn.textContent='Uploading...';"
        "  var xhr=new XMLHttpRequest();"
        "  xhr.open('POST','/update',true);"
        "  xhr.upload.onprogress=function(e){"
        "    if(e.lengthComputable){var p=Math.round(e.loaded/e.total*100);"
        "      bar.style.width=p+'%';s.textContent='Uploading: '+p+'%';}};"
        "  xhr.onload=function(){"
        "    if(xhr.status===200){s.style.color='var(--success)';s.textContent='Success! Rebooting...';"
        "      toast('Update successful!',1);setTimeout(function(){location.reload();},5000);}"
        "    else{s.style.color='var(--danger)';s.textContent='Error: '+xhr.statusText;"
        "      btn.disabled=false;btn.textContent='Retry';toast('Update failed',0);}};"
        "  xhr.onerror=function(){s.style.color='var(--danger)';s.textContent='Network Error';"
        "    btn.disabled=false;btn.textContent='Retry';};"
        "  xhr.send(f);"
        "}"
        "</script>");

    /* Auto-start polling if test already running */
    if (running) {
        snprintf(buf, sizeof(buf),
            "<script>document.getElementById('tprogArea').style.display='block';"
            "document.getElementById('testStartBtn').disabled=true;"
            "document.getElementById('tprogText').textContent='%d/%d';"
            "tpollId=setInterval(tpollStatus,500);</script>", cur_cycle, cycles);
        httpd_resp_sendstr_chunk(req, buf);
    }

    send_page_end(req);
}

