// Mock only the HTTP transport. Exercise the same HTML embedded by ESP-IDF.
const path=require('node:path'),fs=require('node:fs'),assert=require('node:assert/strict');
const {chromium}=require(process.env.PLAYWRIGHT_MODULE||path.resolve('.pio/web-test/node_modules/playwright'));
const html=fs.readFileSync('web/index.html','utf8');
const measureHtml=fs.readFileSync('web/measure.html','utf8');
const config={device:'thermal-01',name:'热成像终端',low:20,high:80,brightness:30,port:1883,ap:'Thermal_123456',ntp:'pool.ntp.org',host:'test.local'};
const state={device_id:'thermal-01',name:'热成像终端',firmware_type:'Thermal 热成像终端',firmware_version:'1.0.0',mac_address:'12:34:56:AB:CD:EF',ap_ssid:config.ap,wifi_ssid:'Test <Network>',wifi_ip:'192.168.1.100',wifi_connected:true,mqtt_connected:true,sensor_state:'ready',clock_synced:true,age_ms:92,measured_seq:55,frame_seq:56,temperature_c:53.74,x:15,y:10,result_age_ms:63,req_ok:27,req_bad:0,req_dup:1,req_expired:0,ota:'idle',phase:'connected',ble_name:'Thermal_123456ABCDEF'};
const pixels=Buffer.alloc(1632,255);
for(let i=0;i<768;i++)pixels.writeInt16LE(1100+Math.round(2700*Math.exp(-(((i%32)-15)**2+((i>>5)-10)**2)/45)),i*2);
// Toggle one pixel every 125 ms and mask its neighbour. Count actual canvas writes.
pixels[1536]&=~2;
const sleep=ms=>new Promise(resolve=>setTimeout(resolve,ms));
async function checkMapSize(page){
 const map=await page.locator('#map').evaluate(c=>{
  const r=c.getBoundingClientRect(),panel=c.closest('article').getBoundingClientRect();
  const layer=c.parentElement.getBoundingClientRect();
  const pixels=c.getContext('2d').getImageData(0,0,32,24).data;
  return {width:r.width,height:r.height,left:r.left-panel.left,right:panel.right-r.right,
          aligned:r.width===layer.width&&r.height===layer.height,
          opaque:pixels.every((v,i)=>i%4!==3||v===255),overflow:document.body.scrollWidth>innerWidth};
 });
 assert(Math.abs(map.width/map.height-4/3)<.002&&map.aligned&&map.opaque,JSON.stringify(map));
 assert(Math.abs(map.left-1)<.1&&Math.abs(map.right-1)<.1&&!map.overflow,JSON.stringify(map));
 return map.width;
}
async function checkPreview(page,stream){
 await page.waitForFunction(()=>window.paints.length>=10);
 stream.times=[];
 const stats=await page.evaluate(async duration=>{
  const start=performance.now();
  window.paints=[];
  await new Promise(done=>setTimeout(done,duration));
  const gaps=window.paints.slice(1).map((p,i)=>p[2]-window.paints[i][2]).sort((a,b)=>a-b);
  return {fps:window.paints.length*1000/(performance.now()-start),
          p95GapMs:Math.round(gaps[Math.floor(gaps.length*.95)]),maxGapMs:Math.round(gaps.at(-1)),
          colors:new Set(window.paints.map(p=>p[0])).size,
          masked:window.paints.every(p=>p[1]===68)};
 },Number(process.env.PREVIEW_TEST_MS||4000));
 console.log('Simulated 8 Hz input:',stats,await page.textContent('#rates'),
             stream.times.length,'requests, longest gap (ms)',Math.max(...stream.times.slice(1).map((t,i)=>t-stream.times[i])));
 assert(stats.fps>=27&&stats.fps<=32&&stats.p95GapMs<60,'preview cadence');
 assert(stats.masked&&stats.colors>2,'interpolate valid pixels only');
 assert(stream.conditional>0&&stream.maxPending===1);
 await page.uncheck('#smooth');
 await page.evaluate(()=>window.paints=[]);
 await sleep(1100);
 const raw=await page.evaluate(()=>window.paints);
 assert(raw.length>=5&&raw.length<=11&&raw.every(([r])=>r===6||r===217));
 await page.check('#smooth');
 stream.mode='stalled';
 await page.waitForFunction(()=>document.getElementById('empty').textContent.includes('等待新帧'));
 assert(await page.isHidden('#marker'));
 assert(stream.duplicates>0);
 assert.equal(await page.locator('#map').evaluate(c=>c.getContext('2d').getImageData(31,23,1,1).data[3]),255);
 // Reboot with a lower device timestamp.
 stream.start=Date.now();
 stream.mode='ready';
 await page.waitForSelector('#marker:visible',{timeout:3000});
 stream.mode='fault';
 await page.waitForFunction(()=>document.getElementById('empty').textContent.includes('探头恢复'));
 assert(await page.isHidden('#marker'));
 stream.mode='ready';
 await page.waitForSelector('#marker:visible');
 stream.mode='offline';
 await page.waitForFunction(()=>document.getElementById('empty').textContent.includes('连接中断'));
 stream.mode='ready';
 await page.waitForSelector('#marker:visible');
 assert.equal(await page.textContent('#temp'),'53.74 °C');
 console.log('PASS interpolation, raw mode, duplicate frames, stale/fault freeze and network recovery');
}
async function checkMeasure(browser,width){
 const page=await browser.newPage({viewport:{width,height:900},hasTouch:width<500});
 const errors=[],body=Buffer.alloc(1632,255);
 for(let i=0;i<768;i++)body.writeInt16LE(1000+i,2*i);
 body[1536]&=~2;
 let seq=0,mode='ready',demo=false,angle=0,lastSample,cal={},slowRequests=0;
 page.setDefaultTimeout(5000);
 page.on('pageerror',e=>errors.push(e.message));
 await page.route('http://terminal/**',async route=>{
  const req=route.request(),path=new URL(req.url()).pathname;
  if(path==='/api/measure')return route.fulfill({body:measureHtml,contentType:'text/html'});
  if(path==='/api/config')return route.fulfill({json:{...config,web_rotation:angle,lcd_rotation:180,...cal}});
  if(path!=='/api/frame')return route.fulfill({status:404});
  if(mode==='jitter'){
   slowRequests++;
   if(slowRequests===3)return route.abort('failed');
   if(slowRequests!==5){seq++;lastSample=Date.now()-120}
  }else if(mode!=='stalled'){seq++;lastSample=Date.now()}
  const headers={'X-Sensor-State':mode==='fault'?'fault':'ready','X-Frame-Seq':String(seq),'X-Frame-Age-Ms':String(30+Date.now()-lastSample)};
  if(mode==='jitter')await sleep(160);
  if(req.headers()['x-frame-seq']===String(seq))return route.fulfill({status:204,headers});
  return route.fulfill({body:demo?pixels:body,headers});
 });
 await page.goto('http://terminal/api/measure');
 await page.waitForSelector('#mark:visible');
 await checkMapSize(page);
 assert.equal(await page.textContent('#value'),'26.70');
 const box=await page.locator('#view .layer').boundingBox();
 const pos=(x,y)=>[box.x+(x+.5)*box.width/32,box.y+(y+.5)*box.height/24];
 await page.mouse.move(...pos(31,23));
 assert.match(await page.textContent('#tip'),/35\.34/);
 if(width<500)await page.touchscreen.tap(...pos(31,23));
 else await page.mouse.click(...pos(31,23));
 assert.equal(await page.textContent('#url'),'/api/measure?x=31&y=23');
 await page.mouse.click(...pos(1,0));
 assert.match(await page.textContent('#summary'),/无有效像素/);
 await page.mouse.move(...pos(20,14));await page.mouse.down();
 await page.mouse.move(...pos(10,6),{steps:5});await page.mouse.up();
 assert.equal(await page.textContent('#value'),'26.70');
 assert.match(await page.textContent('#max'),/29\.36.*20, 14/);
 assert.match(await page.textContent('#min'),/24\.04.*10, 6/);
 assert.equal(await page.textContent('#url'),'/api/measure?x=20&y=14&x2=10&y2=6');
 assert.equal(await page.inputValue('#x2'),'10');
 await page.check('#showGrid');assert(await page.isVisible('#grid'));
 await page.click('#peak');
 assert.equal(await page.textContent('#value'),'35.34');
 assert.equal(await page.textContent('#url'),'/api/measure?x=0&y=0&x2=31&y2=23&mode=max');
 assert.match(await page.textContent('#summary'),/31, 23/);
 await page.click('#point');await page.fill('#x','32');await page.fill('#y','0');
 assert.equal(await page.locator('#coords').evaluate(form=>form.checkValidity()),false);
 await page.fill('#x','15');await page.fill('#y','10');await page.press('#y','Enter');
 assert.equal(await page.textContent('#value'),'26.70');
 if(width===1280){
  await page.evaluate(()=>{
   const notice=document.getElementById('notice');
   window.interruptions=[];
   new MutationObserver(()=>{if(!notice.hidden)window.interruptions.push(notice.textContent)})
    .observe(notice,{attributes:true,attributeFilter:['hidden']});
  });
  mode='jitter';
  await sleep(1800);
  assert.deepEqual(await page.evaluate(()=>window.interruptions),[],'short Wi-Fi delays should not freeze the display');
  assert(slowRequests>=6);
  assert.equal(await page.textContent('#value'),'26.70');
  mode='ready';await sleep(450);
 }
 mode='stalled';
 await page.waitForFunction(()=>document.getElementById('live').textContent==='上一帧');
 assert.equal(await page.textContent('#value'),'26.70');
 await page.waitForSelector('#notice:visible');
 assert.match(await page.textContent('#notice'),/冻结/);
 assert((await page.locator('#notice').boundingBox()).height<50);
 await checkMapSize(page);
 assert.equal(await page.textContent('#value'),'—');
 mode='fault';await page.waitForFunction(()=>document.getElementById('notice').textContent.includes('故障'));
 mode='ready';await page.waitForSelector('#mark:visible');
 await page.click('#area');
 for(const [id,n] of Object.entries({x:10,y:6,x2:20,y2:14}))await page.fill('#'+id,String(n));
 await page.click('#apply');
 assert.equal(await page.textContent('#url'),'/api/measure?x=10&y=6&x2=20&y2=14');
 assert(await page.evaluate(()=>document.body.scrollWidth<=innerWidth));
 demo=true;await page.waitForFunction(()=>document.getElementById('max').textContent.includes('76.00'));
 await page.mouse.move(0,0);
 await page.screenshot({path:'.pio/measure-'+width+'.png',fullPage:true});
 demo=false;
 // Landscape layout stays fixed; rotation config no longer changes the aligned view.
 {
  await page.reload();await page.waitForSelector('#mark:visible');
  const r=await page.locator('#view .layer').boundingBox();
  assert(Math.abs(r.width/r.height-4/3)<.01);
  for(const [x,y] of [[0,0],[0,23],[31,0],[31,23],[15,10]]){
   const px=r.x+r.width*(x+.5)/32,py=r.y+r.height*(y+.5)/24;
   await page.mouse.click(px,py);
   assert.equal(await page.textContent('#url'),'/api/measure?x='+x+'&y='+y);
   assert.equal(await page.textContent('#value'),((1000+32*y+x)/50).toFixed(2));
   const mark=await page.locator('#mark').boundingBox();
   assert(Math.abs(mark.x+mark.width/2-px)<1&&Math.abs(mark.y+mark.height/2-py)<1);
  }
  await page.click('#area');
  const rect=await page.locator('#mark').boundingBox();
  assert(Math.abs(rect.width-11*r.width/32)<1);
  assert(Math.abs(rect.height-9*r.height/24)<1);
  if(width===1280){
   for(const [w,h] of [[1920,1080],[768,1024],[844,390],[360,740]]){
    await page.setViewportSize({width:w,height:h});
    const size=await checkMapSize(page);
    if(w===1920)assert(size>r.width);
    await page.locator('#map').scrollIntoViewIfNeeded();
    const map=await page.locator('#map').boundingBox();
    await page.mouse.click(map.x+map.width*31.5/32,map.y+map.height*23.5/24);
    assert.equal(await page.textContent('#value'),'35.34');
   }
   await page.setViewportSize({width,height:900});
  }
 }
 cal={active_profile:1,p1_name:'EVA',p1_emissivity:1,p1_background:25,p1_gain:1.05,p1_offset:-1.25,p1_window:5,p1_trim:20};
 await page.reload();await page.waitForSelector('#mark:visible');
 assert.equal(await page.textContent('#count'),'25 / 25 有效点');
 assert.equal(await page.textContent('#value'),'26.79');
 assert.equal(await page.textContent('#raw'),'原始 26.70 °C · EVA');
 await page.click('#peak');assert.equal(await page.textContent('#value'),'35.86');
 assert.deepEqual(errors,[]);await page.close();
 console.log('PASS',width,'px: interactive HTTP measurements, calibration, selection, inputs, links, recovery');
}
(async()=>{
 const browser=await chromium.launch({executablePath:process.env.BROWSER_EXE||'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe',headless:true});
 try{
 for(const width of [1280,375]){
 await checkMeasure(browser,width);
 if(process.env.MEASURE_ONLY)continue;
 const page=await browser.newPage({viewport:{width,height:920}});
 const errors=[],writes=[];
 const deviceConfig={...config,web_rotation:0,lcd_rotation:0};
 const stream={start:Date.now(),count:0,mode:'ready',pending:0,maxPending:0,conditional:0,duplicates:0,times:[]};
 await page.addInitScript(()=>{
  window.paints=[];
  const put=CanvasRenderingContext2D.prototype.putImageData;
  CanvasRenderingContext2D.prototype.putImageData=function(image,...args){
   window.paints.push([image.data[0],image.data[4],performance.now()]);
   return put.call(this,image,...args);
  };
 });
 page.on('pageerror',e=>errors.push(e.message));
 await page.route('http://terminal/**',async route=>{
  const r=route.request(),p=new URL(r.url()).pathname;
  if(p==='/')return route.fulfill({body:html,contentType:'text/html'});
  if(r.method()==='POST'){
   writes.push([p,r.postDataJSON(),r.headers()['x-write-key']]);
   if(p==='/api/config')Object.assign(deviceConfig,r.postDataJSON());
   return route.fulfill({status:202,json:{success:true}});
  }
  if(p==='/api/frame'){
   if(stream.mode==='offline')return route.abort('failed');
   stream.maxPending=Math.max(stream.maxPending,++stream.pending);
   const now=Date.now()-stream.start;
   stream.times.push(now);
   if(stream.mode==='ready')stream.index=Math.floor(now/125);
   const ms=stream.index*125,seq=String(56+stream.index);
   const headers={'X-Frame-Seq':seq,'X-Frame-Ms':String(ms+1000),'X-Frame-Age-Ms':String(now-ms+36),
                  'X-Sensor-State':stream.mode==='fault'?'fault':'ready'};
   const previous=r.headers()['x-frame-seq'];
   if(previous)stream.conditional++;
   const body=Buffer.from(pixels);
   body.writeInt16LE(stream.index%2?1000:4000,0);
   await sleep([6,90,10,65][stream.count++%4]);
   stream.pending--;
   if(previous===seq){stream.duplicates++;return route.fulfill({status:204,headers})}
   return route.fulfill({body,headers});
  }
  if(p==='/api/status'&&width===1280)await sleep(400);
  if(p==='/api/status'&&stream.area)return route.fulfill({json:{...state,x2:0,y2:0,
   min_c:-0.02,max_c:72.12,avg_c:53.74,valid_pixels:175,total_pixels:176,
   max_x:0,max_y:0,min_x:15,min_y:10,...stream.area}});
  if(p==='/api/status')return route.fulfill({json:{...state,mqtt_connected:false,result_source:'HTTP',mode:'point'}});
  return route.fulfill({json:p==='/api/config'?{...deviceConfig,mac_address:state.mac_address,pub_topic:'factory/A/up',sub_topic:'factory/A/down'}:{networks:[{ssid:'Test <Network>',rssi:-50}]}});
 });
 await page.goto('http://terminal/');
 await page.waitForSelector('#marker:visible',{timeout:7000});
 await checkMapSize(page);
 assert.equal(await page.locator('#map').evaluate(canvas=>
  canvas.getContext('2d').getImageData(31,23,1,1).data[3]),255,'bottom-right thermal pixel must be painted');
 assert(await page.locator('nav').evaluate(n=>n.scrollWidth<=n.clientWidth));
 await page.screenshot({path:'.pio/overview-'+width+'.png',fullPage:true});
 assert.equal(await page.textContent('#temp'),'53.74 °C');
 assert.equal(await page.textContent('#when'),'HTTP · 0 秒前');
 assert.equal(await page.textContent('#point'),'(15, 10)');
 assert.equal(await page.textContent('#sample'),'#55');
 if(width===1280)await checkPreview(page,stream);
 stream.area={result_source:'MQTT',mode:'all'};
 await page.waitForSelector('#marker.area:visible');
 assert.equal(await page.textContent('#when'),'MQTT · 0 秒前');
 assert.equal(await page.textContent('#measurement'),'最近区域测温');
 assert(await page.isHidden('#temp')&&await page.isVisible('#areaTemps'));
 const readings=page.locator('#areaTemps strong');
 const expected=['72.12 °C','-0.02 °C','53.74 °C'];
 assert.deepEqual(await readings.allTextContents(),expected);
 await page.screenshot({path:'.pio/area-'+width+'.png',fullPage:true});
 assert.equal(await page.textContent('#pixels'),'175 / 176');
 const box=await page.locator('#marker').boundingBox(),map=await page.locator('#map').boundingBox();
 assert(Math.abs(box.x-map.x)<1&&Math.abs(box.y-map.y)<1);
 assert(Math.abs(box.width-map.width*16/32)<1&&Math.abs(box.height-map.height*11/24)<1);
 assert.equal(await page.textContent('#regionInfo'),'矩形 16 × 11');
 assert.equal(await page.textContent('#maxPoint'),'(0, 0)');
 assert.equal(await page.textContent('#minPoint'),'(15, 10)');
 assert(await page.isHidden('#overlay'));
 assert(await page.evaluate(()=>document.body.scrollWidth<=innerWidth),'area overflow');
 stream.area={result_source:'HTTP',mode:'all',mask:'ff'.repeat(96)};
 await page.waitForFunction(()=>document.getElementById('regionInfo').textContent.startsWith('鞋面掩膜'));
 assert(await page.isHidden('#marker'));
 assert(await page.isVisible('#overlay'));
 const overlay=await page.evaluate(()=>{const d=document.getElementById('overlay').getContext('2d').getImageData(0,0,32,24).data;
  return {red:[d[0],d[1],d[2],d[3]],cell:d[(5*32+5)*4+3]}});
 assert(overlay.red[0]===255&&overlay.red[3]===255&&overlay.cell>0);
 await page.screenshot({path:'.pio/area-mask-'+width+'.png',fullPage:true});
 // Two shoe regions cached simultaneously: both masks, both max points and both readings.
 const topMask='ff'.repeat(48)+'00'.repeat(48),botMask='00'.repeat(48)+'ff'.repeat(48);
 stream.area={result_source:'HTTP',mode:'all',mask:botMask,regions:[
  {mask:topMask,max_c:22.11,avg_c:19.87,max_x:20,max_y:3,min_x:1,min_y:1,valid_pixels:200,total_pixels:200,age_ms:10},
  {mask:botMask,max_c:21.44,avg_c:18.62,max_x:8,max_y:17,min_x:2,min_y:13,valid_pixels:200,total_pixels:200,age_ms:12}]};
 await page.waitForFunction(()=>document.getElementById('regionList').textContent.includes('区域 2'));
 assert.match(await page.textContent('#regionList'),/区域 1 高22\.11.*区域 2 高21\.44/);
 const both=await page.evaluate(()=>{const d=document.getElementById('overlay').getContext('2d').getImageData(0,0,32,24).data;
  return {top:d[(3*32+20)*4],bot:d[(17*32+8)*4],tint:d[(6*32+6)*4+3],tint2:d[(18*32+6)*4+3]}});
 assert(both.top===255&&both.bot===255&&both.tint>0&&both.tint2>0);
 await page.screenshot({path:'.pio/area-two-shoes-'+width+'.png',fullPage:true});
 stream.area={result_source:'HTTP',mode:'all',mask:topMask,result_age_ms:3200,regions:[
  {mask:topMask,age_ms:3200,max_x:1,max_y:1,max_c:25,avg_c:20},
  {x:31,y:23,x2:20,y2:18,age_ms:100,max_x:31,max_y:23,max_c:30,avg_c:24}]};
 await page.waitForFunction(()=>document.getElementById('regionList').textContent.includes('区域 2 高30.00'));
 assert.match(await page.textContent('#regionInfo'),/鞋面掩膜/);
 assert.equal(await page.locator('#overlay').evaluate(c=>c.getContext('2d').getImageData(31,23,1,1).data[0]),255);
 await page.waitForFunction(()=>document.getElementById('regionList').textContent.includes('区域 1 高30.00'));
 assert(await page.isVisible('#overlay'));
 stream.area={result_source:'MQTT',mode:'all'};
 await page.waitForSelector('#marker.area:visible');
 assert(await page.isHidden('#overlay'));
 for(const [mode,source,value,label] of [['max','HTTP',72.12,'原始最高温'],['min','MQTT',-0.02,'原始最低温'],['avg','HTTP',53.74,'原始平均温']]){
  stream.area={mode,result_source:source,temperature_c:value,profile_name:'EVA',raw_temperature_c:value-1};
  await page.waitForFunction(label=>document.getElementById('rawLabel').textContent===label,label);
  assert.equal(await page.textContent('#when'),source+' · 0 秒前');
  assert.deepEqual(await readings.allTextContents(),expected);
 }
 stream.area={mode:'max',result_source:'HTTP',temperature_c:72.12,min_c:undefined};
 await page.waitForFunction(()=>document.getElementById('minTemp').textContent==='—');
 assert.deepEqual(await readings.allTextContents(),['72.12 °C','—','53.74 °C']);
 stream.area=false;
 await page.waitForSelector('#marker:not(.area):visible');
 assert.equal(await page.textContent('#when'),'HTTP · 0 秒前');
 assert(await page.isHidden('#areaTemps')&&await page.isHidden('#pixelsRow')&&await page.isHidden('#rawRow'));
 assert(await page.isVisible('#temp'));
 assert.equal(await page.textContent('#temp'),'53.74 °C');
 for(const hash of ['overview','config','mqtt','ota','wifi']){
  await page.click('a[href="#'+hash+'"]');
  await page.waitForSelector('#'+hash+':visible');
  assert(await page.evaluate(()=>document.body.scrollWidth<=innerWidth),hash+' overflow');
 }
 const stopped=stream.count;
 await sleep(350);assert.equal(stream.count,stopped,'preview paused outside overview');
 await page.click('a[href="#overview"]');await page.waitForSelector('#marker:visible');
 assert(stream.count>stopped);
 await page.click('a[href="#wifi"]');
 await page.click('#scan');await page.click('#networks button');
 await page.fill('#connect [name=password]',' pwd|a ');
 await page.click('#connect .primary');
 await page.waitForSelector('#toast:visible');
 assert.deepEqual(writes[0],['/api/wifi/connect',{ssid:'Test <Network>',password:' pwd|a '},undefined]);
 await page.click('a[href="#mqtt"]');
 const pub=page.locator('[name=pub_topic]'),sub=page.locator('[name=sub_topic]');
 assert.equal(await pub.inputValue(),'factory/A/up');
 assert.equal(await sub.inputValue(),'factory/A/down');
 await page.fill('[name=device]','thermal-02');
 assert.equal(await pub.inputValue(),'factory/A/up');
 await page.click('#resetTopics');
 assert.equal(await sub.inputValue(),'self_device/thermal/{MAC}');
 assert.match(await page.textContent('#subPreview'),/self_device\/thermal\/12:34:56:AB:CD:EF/);
 await page.fill('[name=device]','thermal-01');
 assert.equal(await pub.inputValue(),'self_device/thermal/{MAC}');
 await pub.fill('line/MAC/events');
 assert.match(await page.textContent('#pubPreview'),/line\/123456ABCDEF\/events/);
 for(const invalid of ['line/+/cmd','line/#',' cmd','热'.repeat(43),'a'.repeat(115)+'{MAC}']){
  await sub.fill(invalid);await page.click('#system .primary');
  assert.equal(writes.length,1);
  assert.match(await page.textContent('#toast'),/Topic/);
 }
 await page.click('#resetTopics');await page.click('#system .primary');
 await page.waitForFunction(()=>document.getElementById('toast').textContent.includes('已保存'));
 assert.equal(writes[1][0],'/api/config');
 assert.equal(writes[1][1].port,1883);
 assert.equal(writes[1][1].pub_topic,'self_device/thermal/{MAC}');
 assert.equal(writes[1][1].sub_topic,writes[1][1].pub_topic);
 for(const field of ['password','key','ca','tls'])assert(!(field in writes[1][1]));
 assert.equal(writes[1][2],undefined);
 await page.click('a[href="#ota"]');
 const url=page.locator('#upgrade [name=url]');
 await url.fill('https://example.test/thermal_ota.bin');
 assert.equal(await url.evaluate(input=>input.checkValidity()),false);
 await url.fill('http://example.test/thermal_ota.bin');
 page.once('dialog',dialog=>dialog.accept());
 await page.click('#upgrade .primary');
 await page.waitForFunction(()=>document.getElementById('toast').textContent.includes('已提交升级'));
 assert.deepEqual(writes[2],['/api/ota',{url:'http://example.test/thermal_ota.bin',md5:''},undefined]);
 await page.click('a[href="#config"]');
 assert.equal(await page.isChecked('#enableCal'),false);
 await page.check('#enableCal');
 await page.fill('#profileName','哑光');
 await page.selectOption('#profileIndex','2');
 await page.fill('#profileName','亮面');
 await page.fill('[data-field=emissivity]','1');
 await page.click('#fit summary');
 await page.click('#fitRun');
 assert.match(await page.textContent('#fitResult'),/至少/);
 for(const [i,temp] of [30,50,70].entries()){
  await page.fill('[aria-label="原始温度'+(i+1)+'"]',String(temp));
  await page.fill('[aria-label="参考温度'+(i+1)+'"]',String(temp*1.02-0.5));
 }
 await page.click('#fitRun');
 assert.equal(await page.inputValue('[data-field=gain]'),'1.0200');
 assert.equal(await page.inputValue('[data-field=offset]'),'-0.50');
 assert.match(await page.textContent('#fitResult'),/误差 0.00/);
 await page.locator('#calPanel').screenshot({path:'.pio/calibration-'+width+'.png',style:'#toast,#thermalForm>.tools{visibility:hidden}'});
 assert(await page.evaluate(()=>document.body.scrollWidth<=innerWidth));
 await page.selectOption('#profileIndex','1');
 assert.equal(await page.inputValue('#profileName'),'哑光');
 await page.selectOption('#profileIndex','2');
 assert.equal(await page.inputValue('[data-field=gain]'),'1.02');
 await page.selectOption('[name=web_rotation]','90');
 await page.selectOption('[name=lcd_rotation]','270');
 await page.click('#thermalForm .primary');
 await page.waitForFunction(()=>document.getElementById('toast').textContent.includes('已保存'));
 assert.equal(writes[3][1].web_rotation,90);
 assert.equal(writes[3][1].lcd_rotation,270);
 assert.equal(writes[3][1].active_profile,2);
 assert.equal(writes[3][1].p1_name,'哑光');
 assert.equal(writes[3][1].p2_offset,-0.5);
 assert.equal(writes[3][1].p2_window,5);
 await page.reload();
 await page.waitForFunction(()=>document.querySelector('[name=lcd_rotation]').value==='270');
 assert.equal(await page.inputValue('[name=web_rotation]'),'90');
 assert.equal(await page.inputValue('#applied'),'亮面');
 assert.equal(await page.inputValue('[data-field=gain]'),'1.02');
 await page.screenshot({path:'.pio/rotation-'+width+'.png',fullPage:true});
 await page.click('a[href="#overview"]');
 await page.waitForSelector('#marker:visible');
 const rotated=await page.locator('#map').boundingBox(),spot=await page.locator('#marker').boundingBox();
 assert(Math.abs(rotated.width/rotated.height-4/3)<.01);
 assert(Math.abs(spot.x+spot.width/2-rotated.x-rotated.width*(state.x+.5)/32)<1);
 assert(Math.abs(spot.y+spot.height/2-rotated.y-rotated.height*(state.y+.5)/24)<1);
 assert.deepEqual(errors,[]);await page.close();
 console.log('PASS',width,'px: navigation, thermal preview, scan, credentials, partial update, HTTP OTA');
 }
 }finally{await browser.close()}
})().catch(e=>{console.error(e);process.exitCode=1});

