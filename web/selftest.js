// Tự kiểm tra logic JS của index.html (CBOR, đóng gói config, hash ảnh MCUboot).
// Chạy: node web/selftest.js web/index.html firmware/mouse/build/mouse/zephyr/zephyr.signed.bin
const fs=require('fs');
const html=fs.readFileSync(process.argv[2],'utf8');
// khối script chứa phần giao thức (không đụng tới DOM khi nạp)
const src=html.split('<script>').map(s=>s.split('</script>')[0]).find(s=>s.includes('function packConfig'));
const fn=new Function(src+';return {cborEncode,cborDecode,imageHash,packConfig,unpackConfig};');
const m=fn();
const assert=require('assert');
const o={image:0,off:70000,data:new Uint8Array([1,2,3]),len:300,ok:true,s:'hi'};
const r=m.cborDecode(m.cborEncode(o));
assert.deepStrictEqual({...r,data:[...r.data]},{...o,data:[1,2,3]});
const c={dpi:[400,800,1600,26000],dpiIdx:3,poll:1000,btnMap:[1,2,5],debounce:4,lod:2};
assert.deepStrictEqual(m.unpackConfig(new DataView(m.packConfig(c).buffer)),c);
const bin=new Uint8Array(fs.readFileSync(process.argv[3]));
console.log('hash', Buffer.from(m.imageHash(bin)).toString('hex'));
console.log('ok');
