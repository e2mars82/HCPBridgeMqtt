const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const {chromium} = require(process.env.PLAYWRIGHT_MODULE||'playwright');
const root = path.resolve(__dirname,'../..');
const web = path.join(root,'WebUI/webpage');
let language = 'de', connected = true, testPosts = 0, testState = 'idle';
let config = {device_id:'garage',device_name:'Garage',hostname:'HCPBRIDGE',sen_bmp_en:false,sen_bme_en:false,
    sen_i2c_sda:21,sen_i2c_scl:22,sen_StInterval:30,rs485_txd:17,rs485_rxd:16,io_in1_pin:32,io_in2_pin:33,io_out1_pin:25,io_out2_pin:26};
const errors=[];
(async()=>{
    const browser=await chromium.launch({headless:true,executablePath:process.env.CHROME_PATH||'C:/Program Files/Google/Chrome/Application/chrome.exe'});
    try {
        const page=await browser.newPage({viewport:{width:1440,height:1000}});
        page.on('pageerror',e=>errors.push(e.message));
        await page.route('**/*',async route=>{
            const request=route.request(),u=new URL(request.url());
            let data;
            if(u.pathname==='/config'){
                if(request.method()==='POST'){
                    const submitted=request.postDataJSON();
                    config={...config,...submitted,sen_bmp_en:submitted.sen_bmp_en==='on'};
                    return route.fulfill({body:'OK'});
                }
                data=config;
            } else if(u.pathname==='/api/bus/led-test'){
                if(request.method()==='POST'){
                    ++testPosts;
                    assert.equal(request.postDataJSON().isolated,true);
                    if(connected)return route.fulfill({status:409,body:'Test gesperrt: BUS verbunden.'});
                    testState='done';
                    return route.fulfill({status:202,body:'LED-Test vorgemerkt.'});
                }
                data={busConnected:connected,state:testState,txPin:17,rxPin:16,txBytes:testState==='done'?768:0,rxBytes:0};
            } else if(u.pathname==='/status')data={doorstate:'closed',valid:false,currentPosition:0,targetPosition:0,
                state:2,light:false,swversion:'2.1.1',sensors:{temp:'21.5 °C',pres:'1015.2 mbar',_failed:[]},sensor_status:{BMP280:'active'},io:{}};
            else if(u.pathname==='/sysinfo')data={hostname:'HCPBRIDGE',ip:'192.168.1.40',swversion:'2.1.1',buildenv:'esp32',wifistatus:3,rssi:-58,mqttstatus:true,freemem:100000,restart_reason:3,sensors:{BMP280:'active'},io:{}};
            else if(u.pathname==='/api/ui/language'){
                if(request.method()==='POST')language=request.postDataJSON().language;
                data={language};
            }else if(u.pathname==='/events')return route.abort();
            else if(u.pathname==='/command'||u.pathname==='/io'||u.pathname==='/reset'||u.pathname==='/update')
                throw Error('Unexpected hardware action: '+u.pathname);
            else{
                const file=u.pathname==='/'?'index.html':u.pathname==='/flows'?'flows.html':u.pathname.slice(1);
                const target=path.join(web,file);
                if(!fs.existsSync(target))return route.fulfill({status:404,body:''});
                const contentType=file.endsWith('.js')?'application/javascript':file.endsWith('.json')?'application/json':'text/html';
                return route.fulfill({contentType,body:fs.readFileSync(target)});
            }
            return route.fulfill({json:data});
        });
        await page.goto('http://fixture.local/#settings');
        await page.waitForFunction(()=>window.I18N?.ready);
        await page.evaluate(()=>I18N.ready);
        await page.locator('#settings-dialog').waitFor({state:'visible'});
        assert.equal(await page.locator('#settings-overview button').count(),6);
        await page.locator('#settings-tabs [data-settings="sensor"]').click();
        await page.locator('label[for="sen_bmp_en"]').waitFor();
        assert.match(await page.locator('label[for="sen_bmp_en"]').textContent(),/Temperatur \/ Luftdruck/);
        await page.locator('#sen_bmp_en').check();
        page.once('dialog',dialog=>dialog.accept());
        await page.locator('#sensor_conf_form button[type="submit"]').click();
        await page.waitForFunction(()=>document.getElementById('toast').textContent.includes('gespeichert'));
        assert.equal(config.sen_bmp_en,true);
        await page.reload();
        await page.waitForFunction(()=>document.getElementById('sen_bmp_en').checked);
        await page.locator('#settings-tabs [data-settings="pins"]').click();
        assert.equal(await page.locator('#settings-pin-rows tr').count(),15);
        const txRow=page.locator('#settings-pin-rows tr').filter({hasText:'RS485 TX'});
        assert.match(await txRow.textContent(),/17/);
        await txRow.getByRole('button').click();
        await page.waitForFunction(()=>document.getElementById('bus-test-connection').textContent.includes('BUS verbunden'));
        assert.equal(await page.locator('#bus-test-isolated').isDisabled(),true);
        assert.equal(await page.locator('#bus-led-test').isDisabled(),true);
        assert.equal(testPosts,0);
        connected=false;
        await page.waitForFunction(()=>!document.getElementById('bus-test-isolated').disabled);
        await page.locator('#bus-test-isolated').check();
        await page.waitForFunction(()=>!document.getElementById('bus-led-test').disabled);
        await page.locator('#bus-led-test').click();
        await page.waitForFunction(()=>document.getElementById('bus-test-result').textContent.includes('768'));
        assert.equal(testPosts,1);
        connected=true;
        await page.waitForFunction(()=>document.getElementById('bus-led-test').disabled);
        await page.locator('#settings-tabs [data-settings="system"]').click();
        assert.equal(await page.locator('#sysinfo_panel a[href="update"]').count(),1);
        await page.waitForFunction(()=>document.getElementById('si_sensors').textContent.includes('BMP280'));
        await page.locator('#close-settings').click();
        await page.locator('#menu-toggle').click();
        await page.locator('#language-menu-link').click();
        await page.locator('#language-select').selectOption('en');
        await page.waitForFunction(()=>document.documentElement.lang==='en');
        await page.locator('#close-language').click();
        await page.locator('#menu-toggle').click();
        await page.locator('#settings-menu a[href="/#settings"]').click();
        await page.locator('#settings-tabs [data-settings="bus"]').click();
        await page.getByRole('button',{name:'Start LED test',exact:true}).waitFor();
        assert.equal(await page.locator('#bus-led-test').isDisabled(),true);
        await page.locator('#settings-tabs [data-settings="settings"]').click();
        await page.setViewportSize({width:390,height:844});
        assert(await page.locator('#settings-dialog').evaluate(el=>el.scrollWidth<=el.clientWidth+2));
        assert.deepEqual(errors,[]);
        console.log('PASS: BMP checkbox save/reload, grouped settings, 15 GPIO assignments, bus lock, LED start, firmware section, English and mobile width.');
    } finally {await browser.close();}
})().catch(error=>{console.error(error);process.exitCode=1});
