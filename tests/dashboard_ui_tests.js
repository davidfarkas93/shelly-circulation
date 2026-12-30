const fs=require('node:fs'),vm=require('node:vm'),assert=require('node:assert/strict');
const source=fs.readFileSync('firmware/shelly_bootstrap/DashboardUi.h','utf8').match(/R"JS\(([\s\S]*)\)JS";/)[1];
const nodes=new Map(),document={getElementById(id){if(!nodes.has(id))nodes.set(id,{style:{}});return nodes.get(id);}};
const ctx=vm.createContext({document,console});vm.runInContext(source,ctx);
const s={supply_temp_c:46.2,return_temp_c:39.4,temp_delta_c:6.8,config:{target_delta_c:6},pump_running:false,operation_enabled:true,fault_code:'NONE',controller_state:'READY',wifi_connected:true,firmware_version:'test',start_readiness:{manual_block_reason:'WARM_LOOP',technical_remaining_s:0,automatic_cooldown_remaining_s:0,supply_min_c:40},last_stop_reason:'TARGET_REACHED'};
ctx.status=s;vm.runInContext('dashboardStatus(status)',ctx);
assert.equal(nodes.get('supply-value').textContent,'46,2');assert.equal(nodes.get('controller-badge').textContent,'Meleg a kör');assert.equal(nodes.get('manual').disabled,false);
s.supply_temp_c=null;s.return_temp_c=null;s.temp_delta_c=null;s.fault_code='SENSOR_FAULT';s.start_readiness.manual_block_reason='SENSOR_FAULT';s.controller_state='FAULT';s.operation_enabled=false;vm.runInContext('dashboardStatus(status)',ctx);
assert.equal(nodes.get('supply-value').textContent,'—');assert.match(nodes.get('pump-reason').textContent,/Hőmérőhiba/);assert.equal(nodes.get('controller-badge').className,'tag warn');assert.equal(nodes.get('manual').disabled,true);
vm.runInContext('dashboardOffline()',ctx);assert.equal(nodes.get('pump-state').textContent,'Nem ismert');assert.equal(nodes.get('pump-next').textContent,'Nem ismert');assert.equal(nodes.get('connection-dot').className,'dot');assert.equal(nodes.get('delta-value').textContent,'—');
s.supply_temp_c=46.2;s.return_temp_c=39.4;s.temp_delta_c=6.8;s.pump_running=true;s.operation_enabled=true;s.fault_code='NONE';s.controller_state='CIRCULATING';vm.runInContext('dashboardStatus(status)',ctx);
assert.equal(nodes.get('pump-state').textContent,'Keringet');assert.equal(nodes.get('connection-dot').className,'dot online');assert.equal(nodes.get('manual').disabled,false);
console.log('PASS dashboard UI: temperatures, sensor failure, disable, offline and recovery');

s.pump_running=false;s.fault_code='NONE';s.controller_state='COOLDOWN';s.start_readiness={manual_block_reason:'TECHNICAL_INTERVAL',technical_remaining_s:23,automatic_cooldown_remaining_s:593};vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-next').textContent,/0:23/);assert.match(nodes.get('pump-next-detail').textContent,/lejárat nem indít/);
s.start_readiness.manual_block_reason='NO_DEMAND';vm.runInContext('dashboardStatus(status)',ctx);assert.equal(nodes.get('pump-next').textContent,'Most, új kézi kérésre');assert.match(nodes.get('operation-state').textContent,/kézi kérés már megengedett/);
s.start_readiness={manual_block_reason:'SUPPLY_COLD',supply_min_c:40};s.supply_temp_c=32;vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-reason').textContent,/túl hideg/);assert.match(nodes.get('pump-next').textContent,/40/);
s.start_readiness={manual_block_reason:'MAX_RUNTIME',fault_latched:true};vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-next').textContent,/nyugtázás/);
console.log('PASS pump explanation: warm, cold, countdown, manual override, latch and no invented schedule');

s.pump_running=false;s.start_readiness={manual_block_reason:'NO_DEMAND',start_source:'TANK'};
vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('operation-state').textContent,/friss tárolóadat/);
s.start_readiness={manual_block_reason:'NO_DEMAND',start_source:'PRIMING'};s.config.priming_max_s=60;
vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('operation-state').textContent,/60 s előkeringetés/);
s.pump_running=true;s.start_readiness={priming:true,priming_remaining_s:47,cycle_elapsed_s:13,supply_min_c:40};
vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-reason').textContent,/Előkeringetés/);assert.match(nodes.get('pump-next-detail').textContent,/0:47/);
s.pump_running=false;s.start_readiness={manual_block_reason:'PRIMING_COOLDOWN',priming_retry_remaining_s:570};
vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-next').textContent,/9:30/);assert.match(nodes.get('pump-next-detail').textContent,/kézi kérés sem/);
s.start_readiness={manual_block_reason:'TANK_COLD',supply_min_c:40};
vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-reason').textContent,/tároló/);
console.log('PASS tank availability, priming deadline and failed-probe cooldown explanations');

s.config.predictive_enabled=true;s.pump_running=false;s.start_readiness={manual_block_reason:'NO_DEMAND'};s.away_active=true;
vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-reason').textContent,/Távollét/);assert.match(nodes.get('pump-next-detail').textContent,/két perc/);
s.away_active=false;s.comfort_window_open=true;vm.runInContext('dashboardStatus(status)',ctx);assert.equal(nodes.get('pump-next').textContent,'Aktív komfortablak');
s.start_readiness={manual_block_reason:'MAX_RUNTIME',fault_latched:true};vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-next').textContent,/nyugtázás/);
console.log('PASS adaptive state and away explanation preserve hard-fault messages');

s.last_stop_reason='MAX_RUNTIME';s.pump_running=false;s.fault_code='NONE';s.controller_state='COOLDOWN';s.predictive_start_enabled=true;s.start_readiness={manual_block_reason:'TECHNICAL_INTERVAL',technical_remaining_s:590,automatic_cooldown_remaining_s:590};vm.runInContext('dashboardStatus(status)',ctx);assert.match(nodes.get('pump-reason').textContent,/időkorlátot/);assert.match(nodes.get('pump-next').textContent,/9:50/);assert.match(nodes.get('pump-next-detail').textContent,/komfortablakban/);

s.pump_running=true;s.controller_state='CIRCULATING';s.config.ready_return_min_c=38;
s.start_readiness={effective_return_min_c:36,cycle_elapsed_s:15,run_remaining_s:165};
vm.runInContext('dashboardStatus(status)',ctx);
assert.match(nodes.get('operation-state').textContent,/legalább 36 °C.*legfeljebb 6 °C/);

s.config.thermal_control=false;
s.start_readiness.effective_return_min_c=38;
s.return_trend_c=0.25;s.thermal_proposal_s=520;s.thermal_proposals=1;
vm.runInContext('dashboardStatus(status)',ctx);
assert.match(nodes.get('thermal-status').textContent,/megfigyelése.*38 °C.*0,25 °C.*8:40/);
s.config.thermal_control=true;s.pump_running=false;s.controller_state='COOLDOWN';
s.last_stop_reason='THERMAL_LIMIT_REACHED';s.thermal_streak=3;s.thermal_warning=true;
s.thermal_proposal_s=null;s.return_trend_c=null;
vm.runInContext('dashboardStatus(status)',ctx);
assert.match(nodes.get('pump-last-stop').textContent,/Hőkorlát miatt/);
assert.match(nodes.get('thermal-status').textContent,/Sorozat 3.*Ismétlődő/);
assert.doesNotMatch(nodes.get('thermal-status').textContent,/Javasolt leállás|Változás/);
vm.runInContext('dashboardOffline()',ctx);
assert.equal(nodes.get('thermal-status').textContent,'—');
console.log('PASS thermal observation, stop reason, warning and offline state');
