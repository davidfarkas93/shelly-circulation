#pragma once
#include <Arduino.h>
const char LEARNING_HTML[] PROGMEM = R"HTML(
<section id="learning" class="section-card"><div class="section-heading"><div><div class="section-kicker">Megfigyelésből tanul</div><h2>A napok ritmusa</h2><p>A kikapcsolt pumpa mellett észlelt előremenő-melegedésből épülő heti minta.</p></div><span id="learning-badge" class="tag good">Tanulási mód</span></div>
<div class="notice"><strong id="learning-notice-title">Figyel és tanul. A pumpát nem indítja el.</strong><br><span class="subtle">A melegedés feltételezett vízhasználatot jelez. Tartályfelfűtés is okozhat hasonló változást.</span></div>
<div class="learning-summary"><div class="learning-stat"><strong id="accepted-count">—</strong><span>Betanult esemény</span></div><div class="learning-stat"><strong id="pattern-count">—</strong><span>Megfigyelt idősáv</span></div><div class="learning-stat"><strong id="merged-count">—</strong><span>Összevont jelzés</span></div></div>
<p id="learning-state" class="mini-status" role="status">Tanulási adatok betöltése…</p><p id="learning-live" class="mini-status"></p>
<div class="heatmap-top"><h3>Heti használati minta</h3><div class="legend"><span>Kevesebb</span><i style="background:#edf2f3"></i><i style="background:#c3e5d6"></i><i style="background:#79bda3"></i><i style="background:#248567"></i><span>Több</span></div></div>
<div class="comfort-toolbar"><div class="comfort-key"><i aria-hidden="true"></i><span id="comfort-legend">Tanult komfortablak</span><span id="comfort-mode" class="comfort-preview-tag">Előnézet</span></div><button id="comfort-overlay" type="button" aria-pressed="true" aria-controls="weekly-grid">Komfortablakok látszanak</button></div>
<p id="comfort-caption" class="mini-status" role="status">Komfortablakok betöltése…</p>
<div class="heatmap-scroll"><div id="weekly-grid" class="weekly-grid" aria-label="Heti tanulási hőtérkép"></div></div><p id="slot-detail" class="slot-detail">Válassz egy 15 perces mezőt a megfigyelések részleteihez. A szín a friss minták súlyát mutatja.</p>
<details id="comfort-window-list"><summary>Javasolt komfortablakok részletei</summary><div id="comfort-windows" class="slot-list"></div></details>
<section class="section-card" style="margin:18px 0;padding:18px"><div class="section-heading"><div><div class="section-kicker">A szokások változhatnak</div><h3>Automatikus ellenőrző napok</h3></div><span id="review-badge" class="tag">Betöltés…</span></div>
<p id="review-status" class="mini-status"></p><p id="review-schedule" class="mini-status"></p><p>Hetente egy váltakozó hétköznap és egy hétvégi nap. A tanult komfortablak teljes ideje alatt 34 °C-os csökkentett cél érvényes; a pumpa az ablakon belül szükség szerint újraindulhat, a normál védelmi szünetekkel. A pumpa állása alatt figyeli a hőmérsékleti mintát. Kézi igényre a normál cél érvényes.</p>
<p id="review-adjustments" class="mini-status"></p><button id="review-toggle" type="button">Ellenőrző napok</button>
<details><summary>Legutóbbi ellenőrzések</summary><div class="table-scroll"><table><thead><tr><th>Nap és időszak</th><th>Eredmény</th><th>Értékelhető figyelés</th></tr></thead><tbody id="review-events"></tbody></table></div></details>
<p id="review-storage" class="mini-status"></p></section>
<div id="learned-slots" class="slot-list"></div>
<div class="event-header"><h3>Mi alapján tanult?</h3><span>Utolsó 32 esemény</span></div>
<div class="table-scroll"><table><thead><tr><th>Felismerés ideje</th><th>Eredmény</th><th>Előremenő</th><th>Emelkedés</th><th>Meredekség</th><th>Időtartam</th><th>Pumpa állt</th></tr></thead><tbody id="learning-events"></tbody></table></div>
<details><summary>Felismerés és tanulás beállításai</summary><form id="learning-config"><div class="settings-grid">
<label>Tanulás<select name="enabled"><option value="true">Bekapcsolva</option><option value="false">Kikapcsolva</option></select></label>
<label>Minimum emelkedés (°C)<input name="rise_c" type="number" min="1" max="15" step="0.1" required></label>
<label>Minimum meredekség (°C/perc)<input name="slope_c_min" type="number" min="0.5" max="20" step="0.1" required></label>
<label>Indulás / leállítás utáni kizárás (s)<input name="settle_s" type="number" min="60" max="1800" required></label>
<label>Közeli használatok összevonása (s)<input name="merge_s" type="number" min="1200" max="7200" required></label></div>
<p>Legalább 10 másodpercig megerősített emelkedést keres; három mérés mediánja szűri az egyedi tüskéket. Az idősáv súlya nem fogyasztási valószínűség.</p>
<button>Beállítások mentése</button></form><button id="learning-reset" class="danger" type="button" style="margin-top:12px">Tanult minta és napló törlése</button></details>
<pre id="learning-result" role="status"></pre><div class="card-footer"><span id="learning-storage">Tároló ellenőrzése…</span><a href="/api/learning" target="_blank" rel="noopener">Adatok megnyitása ↗</a></div>
</section>
)HTML";
const char LEARNING_JS[] PROGMEM = R"JS(
let learningLoaded=false,selectedSlot=null,latestLearning=null,comfortOverlayVisible=true,learningDataStale=false,comfortListKey='';
const dayNames=['Hétfő','Kedd','Szerda','Csütörtök','Péntek','Szombat','Vasárnap'];
const learningStates={DHW_HEATING:'Tárolófelfűtés – a melegedéseket nem tanulja',BOOT_SETTLING:'Indulás utáni kizárás',POST_PUMP_OR_BOOT_SETTLING:'Indulás/pumpaleállítás utáni kizárás',PUMP_RUNNING:'Pumpa fut – nem tanul',MAINTENANCE:'Karbantartás',SUPPLY_INVALID:'Nincs friss előremenő-mérés',COLLECTING_BASELINE:'Mérési alap gyűjtése',AWAY_NO_LEARNING:'Távollét – a melegedéseket nem tanulja',CLOCK_CHANGED:'Órakorrekció – mérési alap újrakezdése',RISE_CONFIRMING:'Melegedés megerősítése',RISE_RECORDED:'Esemény rögzítve',OBSERVING:'Figyelés',LEARNING_DISABLED:'Tanulás kikapcsolva'};
const outcomes={PROXY_LEARNED:'Betanult (közvetett jel)',MERGED:'Összevonva, új mintát nem ad',TIME_INVALID:'Pontos idő nélkül nem tanulható',LEARNING_DISABLED:'Tanulás tiltva, csak naplózva'};
function slotLabel(i){const q=i%96;return dayNames[Math.floor(i/96)]+' '+String(Math.floor(q/4)).padStart(2,'0')+':'+String(q%4*15).padStart(2,'0');}
function comfortWindowLabel(w){
 if(w.slot_count===672)return 'Egész hét';
 const start=w.start_slot,end=(start+w.slot_count)%672;
 const time=q=>String(Math.floor((q%96)/4)).padStart(2,'0')+':'+String(q%4*15).padStart(2,'0');
 if(end%96===0&&w.slot_count<=96-start%96)return slotLabel(start)+'–24:00';
 return slotLabel(start)+'–'+(Math.floor(start/96)===Math.floor((start+w.slot_count)/96)?time(end):slotLabel(end));
}
function observationAge(days){return days===null||days===undefined?'a megfigyelés kora nem ismert':days===0?'utolsó jel ma':'utolsó jel kb. '+days+' napja';}
function comfortView(s){
 const p=s.comfort_preview,bySlot=new Map();
 if(!p||!['PREVIEW_ONLY','GROUPED_COMFORT'].includes(p.mode)||typeof p.controls_pump!=='boolean'||p.slot_minutes!==15||!Array.isArray(p.windows)||p.windows.length>672)return {available:false,windows:[],bySlot};
 for(const w of p.windows){
  if(!Number.isInteger(w.start_slot)||w.start_slot<0||w.start_slot>=672||!Number.isInteger(w.slot_count)||w.slot_count<1||w.slot_count>672)return {available:false,windows:[],bySlot:new Map()};
  for(let k=0;k<w.slot_count;k++){const i=(w.start_slot+k)%672;if(bySlot.has(i))return {available:false,windows:[],bySlot:new Map()};bySlot.set(i,w);}
 }
 return {available:true,windows:p.windows,bySlot};
}
function detailSlot(s){const x=s.slots.find(x=>x.slot===selectedSlot),w=comfortView(s).bySlot.get(selectedSlot);document.getElementById('slot-detail').textContent=slotLabel(selectedSlot)+(x?' · '+x.events+' esemény, '+x.days+' külön napon · súly: '+x.weight.toFixed(2)+' · mintabiztonsági pontszám: '+Math.round(x.confidence*100)+'% · '+observationAge(x.age_days):' · nincs betanult megfigyelés')+(w?' · Tanult komfortablak: '+comfortWindowLabel(w)+(w.support_days?' · '+w.support_days+' nap támogatása':'')+(s.comfort_preview.controls_pump?' · az ablakban hőmérséklet szerint vezérel.':' · csak előnézet, nem indít pumpát.'):' · Nincs tanult komfortablak.');}
function renderComfort(s,view){
 const button=document.getElementById('comfort-overlay');button.disabled=!view.available;button.setAttribute('aria-pressed',String(comfortOverlayVisible));button.textContent=comfortOverlayVisible?'Komfortablakok látszanak':'Komfortablakok rejtve';
 document.getElementById('comfort-caption').textContent=!view.available?'Ehhez a firmware-hez még nincs komfortablak-előnézet.':!view.windows.length?'Még nincs megfigyelés, amelyből komfortablakot rajzolhatnánk.':view.windows.length+' javasolt ablak · '+s.comfort_preview.lead_minutes+' perccel korábbi kezdés · Az összeérő ablakokat összevonjuk. Csak előnézet: a pumpát nem vezérli. Az egyszer megfigyelt mintákat is mutatja.';
 if(learningDataStale)document.getElementById('comfort-caption').textContent='Nincs friss adat. A hőtérkép és a komfortablakok az utolsó lekérés előnézetét mutatják.';
 const p=s.comfort_preview;
 document.getElementById('comfort-mode').textContent=p&&p.controls_pump?'Vezérlés BE':'Előnézet';
 if(view.available&&p.mode==='GROUPED_COMFORT'&&!learningDataStale)document.getElementById('comfort-caption').textContent=view.windows.length+' tanult ablak · Hétköznap/hétvége · Legalább 2 nap, 30 perces időtűréssel · 15 perccel korábbi kezdés. '+(p.controls_pump?'Hőmérséklet alapján keringet. ':'A pumpát még nem vezérli. ')+(p.away_active?'Távollét: automatika szünetel.':p.away_fresh?'Friss jel: nincs távolléti tiltás.':'Nincs friss távollétjel: helyi működés.');
 const key=JSON.stringify([view.available,view.windows]);if(key===comfortListKey)return;comfortListKey=key;
 const list=document.getElementById('comfort-windows');list.replaceChildren();
 for(const w of view.windows){const chip=document.createElement('button');chip.type='button';chip.className='slot-chip comfort-chip';chip.textContent=comfortWindowLabel(w)+' · '+(w.support_days?w.support_days+' nap · ':'')+observationAge(w.latest_age_days);chip.onclick=()=>{selectedSlot=w.start_slot;detailSlot(latestLearning);updateSelection();};list.appendChild(chip);}
 if(!view.windows.length){const empty=document.createElement('p');empty.className='empty';empty.textContent=view.available?'Még nincs javasolt ablak.':'Nincs elérhető komfortablak-előnézet.';list.appendChild(empty);}
}

function reviewDate(day){return day?new Date(day*86400000).toLocaleDateString('hu-HU',{timeZone:'UTC'}):'Óraszinkronra vár';}
const reviewStates={WAITING_FOR_TIME:'Óraszinkronra vár',TIME_INVALID:'Nincs érvényes idő',DISABLED:'Kikapcsolva',NORMAL_DAY:'Ma normál komfortüzem',AUTOMATION_DISABLED:'Az automatika vagy tanulás szünetel',PRESENCE_UNCONFIRMED:'Nincs friss, igazolt otthonlét',HEATING_OR_UNKNOWN:'Felfűtés zajlik vagy nincs friss felfűtési adat',TANK_UNAVAILABLE:'Nincs igazoltan meleg tároló',SENSOR_OR_CONTROLLER_FAULT:'Mérési vagy vezérlési hiba',OUTSIDE_WINDOW:'Komfortablakra vár',REDUCED_CYCLE:'Csökkentett célú keringetés fut',SETTLING:'Pumpaleállítás utáni mérési kizárás',PIPE_TOO_WARM:'Az előremenő még túl meleg a negatív értékeléshez',OBSERVING:'Megfigyelés – 34 °C-os komfortcél fenntartása'};
function renderReview(s){
 const r=s.comfort_preview&&s.comfort_preview.review;if(!r){document.getElementById('review-status').textContent='Az ellenőrző napok állapota nem elérhető.';return;}
 const badge=document.getElementById('review-badge');badge.textContent=!r.enabled?'Kikapcsolva':r.review_day?'Ellenőrző nap':'Normál nap';badge.className='tag '+(r.active?'good':'');
 document.getElementById('review-status').textContent=(reviewStates[r.state]||r.state)+' · ebben a negyedórában '+r.exposure_s+' s értékelhető figyelés / legalább '+r.minimum_exposure_s+' s szükséges.';
 document.getElementById('review-schedule').textContent='Következő hétköznap: '+reviewDate(r.next_weekday)+' · hétvége: '+reviewDate(r.next_weekend)+'. A választott napok hetente változnak.';
 const a=r.adjustments||[];document.getElementById('review-adjustments').textContent=a.length?a.map(x=>(x.group==='WEEKDAY'?'Hétköznap':'Hétvége')+' '+String(Math.floor(x.quarter/4)).padStart(2,'0')+':'+String(x.quarter%4*15).padStart(2,'0')+' · '+x.confirmations+' megerősítés, '+x.negative_checks+' jel nélküli próba · súly '+Math.round(x.multiplier*100)+'%').join(' | '):'Még nincs lezárt ellenőrzés. Az első két jel nélküli próba nem gyengít; utána próbánként 15%-kal csökken a súly. Felismert használat visszaállítja.';
 const button=document.getElementById('review-toggle');button.textContent=r.enabled?'Ellenőrző napok kikapcsolása':'Ellenőrző napok bekapcsolása';button.onclick=()=>command('/api/learning/review',new URLSearchParams({enabled:String(!r.enabled)}));
 document.getElementById('review-storage').textContent=(!r.storage_ok?'Ellenőrzési napló mentési hibája. ':r.pending_save?'Új ellenőrzési adatok kötegelt mentésre várnak. ':'Ellenőrzési adatok mentve. ')+(r.storage_fallback?'Sérült rekord miatt az ellenőrzési korrekciók újrakezdődtek. ':'')+'Távollét, felfűtés, meleg cső vagy hiányos megfigyelés nem gyengít.';
 const outcomes={PROXY_CONFIRMED:'Használati jel megerősítette',OBSERVABLE_NO_PROXY:'Értékelhető időszak, használati jel nélkül',INSUFFICIENT_EXPOSURE:'Nem volt elég megfigyelhető idő',EXCLUDED:'Kizárt: hiányos vagy zavart megfigyelés'};
 const body=document.getElementById('review-events');body.replaceChildren();for(const e of [...(r.events||[])].reverse()){const row=document.createElement('tr');for(const value of [reviewDate(e.day)+' · '+slotLabel(e.slot),outcomes[e.outcome]||e.outcome,e.exposure_s+' s']){const cell=document.createElement('td');cell.textContent=value;row.appendChild(cell);}body.appendChild(row);}
}
function renderLearning(s){
 renderReview(s);
 latestLearning=s;
 document.getElementById('accepted-count').textContent=String(s.accepted);
 document.getElementById('pattern-count').textContent=String(s.slots.length);
 document.getElementById('merged-count').textContent=String(s.merged);
 document.getElementById('learning-notice-title').textContent=s.predictive_start_enabled?'Tanult komfortablakok alapján keringet. Távollétkor az automatika szünetel.':'Figyel és tanul. A pumpát nem indítja el.';
 const badge=document.getElementById('learning-badge');badge.textContent=!s.learning_enabled?'Tanulás szünetel':!s.time_valid?'Óraszinkronra vár':s.predictive_start_enabled?'Adaptív vezérlés':'Tanulási mód';badge.className='tag '+(s.learning_enabled&&s.time_valid?'good':'warn');
 document.getElementById('learning-state').textContent=(s.learning_enabled?'Tanulás BE':'Tanulás KI')+' · Előreindítás '+(s.predictive_start_enabled?'BE':'KI')+' · '+(s.time_valid?'Budapesti idő szinkronizálva':'NTP-szinkronra vár: időmintát még nem tanul')+' · '+s.accepted+' betanult, '+s.merged+' összevont esemény';
 document.getElementById('learning-live').textContent=(learningStates[s.detector_state]||s.detector_state)+' · emelkedés '+s.rise_c.toFixed(2)+' °C · meredekség '+s.slope_c_min.toFixed(2)+' °C/perc'+(s.settle_remaining_s?' · kizárás még '+s.settle_remaining_s+' s':'');
 document.getElementById('learning-storage').textContent=(!s.storage_ok?'Tárolási hiba: az új adatok elveszhetnek újraindításkor. ':s.pending_save?'Új adatok még RAM-ban; kötegelt mentésre várnak (legalább 5 perces írásköz). ':'Modell mentve. ')+(s.storage_fallback?'Korábbi sérült modell helyett üresből indult. ':'')+'Mentések ebben az indításban: '+s.writes_this_boot;
 const grid=document.getElementById('weekly-grid');grid.setAttribute('data-stale',String(learningDataStale));const comfort=comfortView(s);renderComfort(s,comfort);
 const slots=new Map(s.slots.map(x=>[x.slot,x]));
 if(!grid.children.length){
 const hours=document.createElement('div');hours.className='heat-hours';hours.appendChild(document.createElement('span'));for(let h=0;h<24;h++){const x=document.createElement('span');x.textContent=String(h).padStart(2,'0');hours.appendChild(x);}grid.appendChild(hours);
 for(let d=0;d<7;d++){const row=document.createElement('div');row.className='heat-row';const label=document.createElement('span');label.textContent=dayNames[d];label.className='heat-day';row.appendChild(label);
 for(let q=0;q<96;q++){const i=d*96+q,b=document.createElement('button');b.type='button';b.className='heat-cell';b.onclick=()=>{selectedSlot=i;detailSlot(latestLearning);updateSelection();};row.appendChild(b);}grid.appendChild(row);}}
 for(let i=0;i<672;i++){const x=slots.get(i),w=comfort.bySlot.get(i),b=grid.children[Math.floor(i/96)+1].children[i%96+1];b.style.backgroundColor=x?'hsl(158 38% '+(86-Math.min(1,x.weight/1.4)*54)+'%)':'#edf2f3';b.className='heat-cell'+(w&&comfortOverlayVisible?' comfort-cell'+(!x?' comfort-unobserved':'')+(i===w.start_slot?' comfort-start':'')+((i+1)%672===(w.start_slot+w.slot_count)%672?' comfort-end':''):'');b.title=slotLabel(i)+(x?' · '+x.events+' esemény · '+observationAge(x.age_days):' · nincs minta')+(w?' · Tanult komfortablak: '+comfortWindowLabel(w)+(s.comfort_preview.controls_pump?' (hőfoktartás)':' (előnézet)'):'');b.setAttribute('aria-label',b.title);b.setAttribute('aria-pressed',String(i===selectedSlot));}
 if(selectedSlot!==null)detailSlot(s);
 const top=document.getElementById('learned-slots');top.replaceChildren();
 if(s.slots.length){for(const x of [...s.slots].sort((a,b)=>b.weight-a.weight).slice(0,8)){const chip=document.createElement('button');chip.type='button';chip.className='slot-chip';chip.textContent=slotLabel(x.slot)+' · '+x.events+' jel / '+x.days+' nap';chip.onclick=()=>{selectedSlot=x.slot;detailSlot(latestLearning);updateSelection();};top.appendChild(chip);}}
 else{const empty=document.createElement('p');empty.className='empty';empty.textContent='A mintád még alakul. Az első megfelelő melegedés után itt jelennek meg a tanult idősávok.';top.appendChild(empty);}
 const body=document.getElementById('learning-events');body.replaceChildren();for(const e of [...s.events].reverse()){const row=document.createElement('tr');const vals=[e.utc?new Date(e.utc*1000).toLocaleString('hu-HU',{timeZone:'Europe/Budapest'}):'Pontos idő nélkül',outcomes[e.outcome]||e.outcome,e.from_c.toFixed(2)+' → '+e.to_c.toFixed(2)+' °C','+'+e.rise_c.toFixed(2)+' °C',e.slope_c_min.toFixed(2)+' °C/perc',e.duration_s+' s',Math.floor(e.pump_off_s/60)+' perc'];for(const v of vals){const td=document.createElement('td');td.textContent=v;if(v===(outcomes[e.outcome]||e.outcome))td.className=e.outcome==='PROXY_LEARNED'?'outcome-learned':e.outcome==='MERGED'?'outcome-merged':'';row.appendChild(td);}body.appendChild(row);}
 if(!s.events.length){const row=document.createElement('tr'),td=document.createElement('td');td.colSpan=7;td.className='empty';td.textContent='Még nincs felismert esemény. A pumpa futását és az utána következő kizárási időt nem tanulja vissza.';row.appendChild(td);body.appendChild(row);}
 if(!learningLoaded){for(const [key,value] of Object.entries(s.config)){const field=document.querySelector('#learning-config [name='+key+']');if(field)field.value=String(value);}learningLoaded=true;}
}
function updateSelection(){const grid=document.getElementById('weekly-grid');for(let i=0;i<672;i++)grid.children[Math.floor(i/96)+1].children[i%96+1].setAttribute('aria-pressed',String(i===selectedSlot));}
document.getElementById('comfort-overlay').onclick=()=>{comfortOverlayVisible=!comfortOverlayVisible;if(latestLearning)renderLearning(latestLearning);};
async function refreshLearning(){try{const r=await fetch('/api/learning');if(!r.ok)throw Error(r.status);const s=await r.json();learningDataStale=false;renderLearning(s);}catch(e){learningDataStale=true;document.getElementById('review-badge').textContent='Nincs friss adat';document.getElementById('review-status').textContent='Az ellenőrzések utolsó ismert állapota látszik; a vezérlő jelenleg nem elérhető.';document.getElementById('learning-state').textContent='A tanulási adatok nem frissülnek: '+e;document.getElementById('learning-badge').textContent='Nincs friss adat';document.getElementById('learning-badge').className='tag warn';document.getElementById('weekly-grid').setAttribute('data-stale','true');document.getElementById('comfort-caption').textContent='Nincs friss adat. A hőtérkép és a komfortablakok az utolsó lekérés előnézetét mutatják.';}}
document.getElementById('learning-config').onsubmit=async e=>{e.preventDefault();await command('/api/learning/config',new URLSearchParams(new FormData(e.target)));document.getElementById('learning-result').textContent=out.textContent;await refreshLearning();};
document.getElementById('learning-reset').onclick=async()=>{if(confirm('Törlöd a teljes tanult mintát és az eseménynaplót? A beállítások megmaradnak.')){await command('/api/learning/reset',new URLSearchParams());document.getElementById('learning-result').textContent=out.textContent;await refreshLearning();}};
refreshLearning();setInterval(refreshLearning,5000);
)JS";
