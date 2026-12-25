const fs=require('fs');
const html=fs.readFileSync('F:/墨水屏项目/256x64_16gray_studio.html','utf8');
const m=html.match(/<script>([\s\S]*?)<\/script>/);
const W=1024,H=256;let lastImage=null;
function makeCtx(){return{createImageData:(w,h)=>({width:w,height:h,data:new Uint8ClampedArray(w*h*4)}),putImageData:(i)=>{lastImage=i;},getImageData:(x,y,w,h)=>({data:new Uint8ClampedArray(w*h*4)}),drawImage:()=>{},save:()=>{},restore:()=>{},beginPath:()=>{},moveTo:()=>{},lineTo:()=>{},stroke:()=>{},strokeRect:()=>{},clearRect:()=>{},fillRect:()=>{},fillText:()=>{}};}
function makeCanvas(){const c={width:W,height:H,style:{},_c:makeCtx()};c.getContext=()=>c._c;c.toDataURL=()=>'';return c;}
const elems=new Map();function makeEl(id){if(elems.has(id))return elems.get(id);const el={id,textContent:'',innerHTML:'',value:'0',checked:false,className:'',style:{},children:[],appendChild(c){this.children.push(c);return c;},onclick:null,oninput:null,onchange:null};elems.set(id,el);return el;}
const cv=makeCanvas();
const document={getElementById:(id)=>id==='screen'?cv:makeEl(id),createElement:(t)=>t==='canvas'?makeCanvas():makeEl('t')};
let rafCb=null;const requestAnimationFrame=(cb)=>{rafCb=cb;return 1;};
let now=1000;const performance={now:()=>now};
new Function('document','performance','requestAnimationFrame','navigator',m[1])(document,performance,requestAnimationFrame,{clipboard:{writeText:()=>Promise.resolve()}});
const list=elems.get('list');const items=list.children.slice();
console.log('items',items.length,'meta',elems.get('meta').textContent);
items.forEach((it,i)=>{ if(it.onclick) it.onclick(); now+=500; if(rafCb){const cb=rafCb;rafCb=null;cb(now);} const d=lastImage.data; let sum=0; for(let k=0;k<d.length;k+=4) sum+=d[k]; console.log(i, elems.get('meta').textContent, 'sum', sum); });
