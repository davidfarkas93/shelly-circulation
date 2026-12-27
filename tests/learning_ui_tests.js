const fs=require('node:fs'),vm=require('node:vm'),assert=require('node:assert/strict');
const source=fs.readFileSync('firmware/shelly_bootstrap/LearningUi.h','utf8').match(/R"JS\(([\s\S]*)\)JS";/)[1];
class Element {
 constructor(){this.children=[];this.textContent='';this.style={};}
 replaceChildren(...v){this.children=v;}
 appendChild(v){this.children.push(v);return v;}
 setAttribute(k,v){this[k]=v;}
}
const nodes=new Map();
const document={getElementById(id){if(!nodes.has(id))nodes.set(id,new Element());return nodes.get(id);},createElement(){return new Element();},querySelector(){return null;}};
let fail=false;
const data={learning_enabled:true,time_valid:true,accepted:2,merged:1,detector_state:'OBSERVING',rise_c:0,slope_c_min:0,settle_remaining_s:0,storage_ok:true,pending_save:false,storage_fallback:false,writes_this_boot:1,config:{enabled:true,rise_c:3},slots:[{slot:200,events:2,days:2,weight:.7,confidence:.25}],events:[{utc:1795000000,outcome:'PROXY_LEARNED',from_c:25,to_c:29,rise_c:4,slope_c_min:3,duration_s:80,pump_off_s:500}]};
const context=vm.createContext({document,console,URLSearchParams,FormData:class{},confirm:()=>false,setInterval:()=>0,command:async()=>{},fetch:async()=>{if(fail)throw Error('offline');return {ok:true,json:async()=>data};}});
vm.runInContext(source,context);
(async()=>{
 await vm.runInContext('refreshLearning()',context);
 const grid=nodes.get('weekly-grid');const initialCell=grid.children[3].children[9];await vm.runInContext('refreshLearning()',context);assert.equal(grid.children[3].children[9],initialCell); assert.equal(grid.children.length,8);
 assert.equal(grid.children.slice(1).reduce((n,row)=>n+row.children.length-1,0),672);
 grid.children[3].children[9].onclick();assert.match(nodes.get('slot-detail').textContent,/2 esemény, 2 külön napon/);
 assert.match(nodes.get('learning-state').textContent,/Előreindítás KI/);
 assert.match(nodes.get('learning-events').children[0].children[1].textContent,/közvetett jel/);
 data.slots[0].age_days=4;
 data.comfort_preview={mode:'PREVIEW_ONLY',controls_pump:false,lead_minutes:15,slot_minutes:15,windows:[{start_slot:199,slot_count:2,latest_age_days:4},{start_slot:671,slot_count:2,latest_age_days:1}]};
 await vm.runInContext('refreshLearning()',context);
 data.comfort_preview.review={enabled:true,review_day:true,active:true,state:'OBSERVING',target_c:34,exposure_s:301,minimum_exposure_s:300,next_weekday:20786,next_weekend:20787,storage_ok:true,pending_save:false,adjustments:[{group:'WEEKDAY',quarter:28,confirmations:1,negative_checks:4,multiplier:.723}],events:[{day:20783,slot:316,exposure_s:600,outcome:'OBSERVABLE_NO_PROXY'}]};
 await vm.runInContext('refreshLearning()',context);
 assert.match(nodes.get('review-status').textContent,/Megfigyelés.*301 s/);assert.match(nodes.get('review-adjustments').textContent,/72%/);assert.match(nodes.get('review-events').children[0].children[1].textContent,/használati jel nélkül/);assert.match(nodes.get('review-toggle').textContent,/kikapcsolása/);
 const cell=i=>grid.children[Math.floor(i/96)+1].children[i%96+1];
 assert.match(cell(199).className,/comfort-unobserved/);assert.match(cell(200).className,/comfort-cell/);assert.doesNotMatch(cell(200).className,/unobserved/);
 assert.match(cell(671).className,/comfort-start/);assert.match(cell(0).className,/comfort-end/);
 const observedColor=cell(200).style.backgroundColor;
 cell(199).onclick();assert.match(nodes.get('slot-detail').textContent,/nincs betanult megfigyelés.*komfortablak/);assert.match(nodes.get('slot-detail').textContent,/nem indít pumpát/);
 cell(200).onclick();assert.match(nodes.get('slot-detail').textContent,/kb. 4 napja/);
 assert.match(nodes.get('comfort-caption').textContent,/2 javasolt ablak/);
 const chip=nodes.get('comfort-windows').children[0];await vm.runInContext('refreshLearning()',context);assert.equal(nodes.get('comfort-windows').children[0],chip);
 nodes.get('comfort-overlay').onclick();assert.doesNotMatch(cell(200).className,/comfort-cell/);assert.equal(cell(200).style.backgroundColor,observedColor);assert.equal(cell(200)['aria-pressed'],'true');
 nodes.get('comfort-overlay').onclick();assert.match(cell(200).className,/comfort-cell/);
 assert.equal(vm.runInContext('comfortWindowLabel({start_slot:671,slot_count:2})',context),'Vasárnap 23:45–Hétfő 00:15');
 assert.equal(vm.runInContext('comfortWindowLabel({start_slot:94,slot_count:2})',context),'Hétfő 23:30–24:00');
 assert.equal(vm.runInContext('comfortWindowLabel({start_slot:0,slot_count:672})',context),'Egész hét');
 assert.equal(vm.runInContext('comfortWindowLabel({start_slot:1,slot_count:671})',context),'Hétfő 00:15–Hétfő 00:00');
 data.comfort_preview.windows=[{start_slot:672,slot_count:2}];await vm.runInContext('refreshLearning()',context);assert.equal(nodes.get('comfort-overlay').disabled,true);assert.doesNotMatch(cell(200).className,/comfort-cell/);
 data.comfort_preview.windows=[];await vm.runInContext('refreshLearning()',context);assert.match(nodes.get('comfort-caption').textContent,/Még nincs megfigyelés/);
 data.predictive_start_enabled=true;data.comfort_preview={mode:'GROUPED_COMFORT',controls_pump:true,slot_minutes:15,lead_minutes:15,away_active:true,away_fresh:true,windows:[{start_slot:199,slot_count:2,support_days:3,latest_age_days:1}]};
 await vm.runInContext('refreshLearning()',context);assert.match(nodes.get('learning-state').textContent,/Előreindítás BE/);assert.match(nodes.get('comfort-caption').textContent,/Hétköznap\/hétvége/);assert.match(nodes.get('comfort-caption').textContent,/Távollét/);assert.equal(nodes.get('comfort-mode').textContent,'Vezérlés BE');
 cell(200).onclick();assert.match(nodes.get('slot-detail').textContent,/3 nap támogatása/);assert.doesNotMatch(nodes.get('slot-detail').textContent,/nem indít pumpát/);
 data.time_valid=false;data.storage_ok=false;await vm.runInContext('refreshLearning()',context);
 assert.match(nodes.get('learning-state').textContent,/NTP/);assert.match(nodes.get('learning-storage').textContent,/Tárolási hiba/);
 fail=true;await vm.runInContext('refreshLearning()',context);assert.match(nodes.get('learning-state').textContent,/nem frissülnek/);
 nodes.get('comfort-overlay').onclick();assert.equal(grid['data-stale'],'true');assert.match(nodes.get('comfort-caption').textContent,/Nincs friss adat/);
 fail=false;await vm.runInContext('refreshLearning()',context);assert.equal(grid['data-stale'],'false');
 console.log('PASS comfort overlay: independent colours/toggle, lead-only cells, week wrap, age, malformed/empty/offline and stable focus');
 console.log('PASS learning UI: 672 slots, evidence, selection, offline/time/storage states');
})().catch(e=>{console.error(e);process.exitCode=1;});
