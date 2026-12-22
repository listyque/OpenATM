'use strict';
const $=q=>document.querySelector(q), all=q=>[...document.querySelectorAll(q)];
const boot=location.pathname.endsWith('multiboot.html'), en=location.search.includes('en');
const t=(ru,english)=>en?english:ru;
const title=boot?'Multiboot':'Launcher';
document.documentElement.lang=t('ru','en');
document.title='OpenATM · '+title;
all('nav a')[+boot].className='on';
if(en)all('nav a').forEach(el=>el.href+='?en');
$('#lang').textContent=t('EN','RU');
$('#lang').onclick=()=>location.search=t('en','');
$('#issue').textContent='PROJECT X　/　LCD';
$('h1').textContent=title;
const colors=boot?['#8ad6ff','#ffd796']:['#ffabce','#83e7d8'];
const washes=boot?['#17334b','#573320']:['#472034','#123e40'];
const slides=boot?['Glacier','Jade','Apricot','Guava','Yuzu','Titanium'].flatMap(x=>
 ['dark','light'].map((m,i)=>[x.toLowerCase()+'-'+m,x+' · '+t(i?'Светлая':'Тёмная',i?'Light':'Dark')])):
 [['00-orchid','Grid / Orchid'],['00-lagoon','Default / Lagoon'],['01-rail','PS5'],['02-tiles','Xbox Series X'],['03-wide','Switch 2'],['04-neon',t('Неоновый город','Neon city')],['05-cartridge',t('Картриджи','Cartridges')],['06-arcade','Raster Arcade']];
const names=boot?[t('Тёмная','Dark'),t('Светлая','Light')]:slides.map(s=>s[1]);
const media=i=>'media/'+slides[i][0];
const notes=boot?[
 t('Выбор системы и переход в настройки экрана. Проследите за светлой полосой выделения на тёмном фоне Glacier.','Follow the pale focus bar through the boot list and display settings in Glacier Dark.'),
 t('Светлая версия Glacier. Тот же маршрут помогает сравнить контраст текста и движение боковой панели.','The same route in Glacier Light makes it easy to compare text contrast and the sliding sidebar.')
]:[
 t('Сетка платформ в тёмной палитре Guava. В короткой петле видно, как рамка переходит между соседними консолями.','A platform grid in Guava Dark. Watch the focus ring move between consoles in this short loop.'),
 t('Список платформ в светлой палитре Jade. При смене строки меняется и крупное изображение консоли.','A platform list in Jade Light. The hardware illustration changes as the highlight moves.')
];
const film=$('#film'), play=$('#play'), duet=$('#duet'), seek=$('#seek');
const pair=names.slice(0,2).map((name,i)=>{
 const block=document.createElement('div');
 block.innerHTML='<select aria-label="'+t('Тема','Theme')+' '+(i+1)+'">'+names.map((n,j)=>'<option '+(i===j?'selected':'')+'>'+n+'</option>').join('')+'</select><video muted playsinline preload="metadata" poster="'+media(i)+'.png" src="'+media(i)+'.mp4"></video>';
 $('.pair').append(block);
 block.firstChild.onchange=()=>{
  stop();
  const j=block.firstChild.selectedIndex;
  block.lastChild.poster=media(j)+'.png';block.lastChild.src=media(j)+'.mp4';
  block.lastChild.onloadedmetadata=()=>rate(speed);
  seek.value=0;pair.forEach(v=>v.currentTime=0);
 };
 return block.lastChild;
});
let speed=1;
function rate(value){
 speed=value;
 [film,...pair].forEach(v=>v.playbackRate=value);
 all('.rates button').forEach(b=>b.classList.toggle('on',+b.value===speed));
}
all('.rates').forEach(row=>[.25,.5,1].forEach(n=>{
 const b=document.createElement('button');b.value=n;b.textContent=n+'×';b.onclick=()=>rate(n);row.append(b);
}));
function labels(){
 play.textContent=film.paused?t('▶　Смотреть','▶　Play'):t('Ⅱ　Пауза','Ⅱ　Pause');
 duet.textContent=pair[0].paused?t('▶　Запустить вместе','▶　Play together'):t('Ⅱ　Пауза','Ⅱ　Pause');
}
function stop(){pair.forEach(v=>v.pause());labels()}
function sync(){
 const [a,b]=pair;
 if(a.paused)return;
 if(Math.abs(a.currentTime-b.currentTime)>.055)b.currentTime=a.currentTime;
 seek.value=a.currentTime/a.duration||0;
 requestAnimationFrame(sync);
}
duet.onclick=async()=>{
 if(!pair[0].paused)return stop();
 film.pause();
 if(pair[0].ended || +seek.value>=.999)pair.forEach(v=>v.currentTime=0);
 try{await Promise.all(pair.map(v=>v.play()));labels();sync()}catch{stop();pair.forEach(v=>v.controls=true)}
};
pair.forEach(v=>v.loop=true);
seek.oninput=()=>{stop();pair.forEach(v=>{if(v.duration)v.currentTime=seek.value*v.duration})};
film.onclick=()=>play.click();
film.onplay=stop;film.onpause=labels;
play.onclick=()=>film.paused?film.play():film.pause();
function select(i){
 const at=boot&&!film.paused?film.currentTime:0, running=!film.paused;

 document.documentElement.style.setProperty('--a',colors[(i+2)%2]);
 document.documentElement.style.setProperty('--wash',washes[(i+2)%2]);
 $('#intro').textContent=i===-1?t('Восемь тем за три секунды. Выберите тему ниже, чтобы рассмотреть её переход на повторе, или сравните две рядом.','Eight layouts in three seconds. Choose a theme to loop its transition, or compare two side by side.'):notes[i]||t('Короткий переход между платформами в теме «'+names[i]+'». Посмотрите на движение карточек при смене выделения.','A short platform transition in '+names[i]+'. Follow the cards as the selection changes.');
 film.poster=media(Math.max(0,i))+'.png';
 film.src=$('#save').href=(i<0?'media/launcher':media(i))+'.mp4';
 film.onloadedmetadata=()=>{if(at)film.currentTime=at;rate(speed)};
 if(running)film.play();
 all('#looks button').forEach((b,j)=>b.classList.toggle('on',i===Number(b.dataset.id)));
 labels();
}
names.forEach((name,i)=>{
 const b=document.createElement('button');b.dataset.id=i;b.textContent=name.split(' / ').pop();
 b.style.setProperty('--sw',colors[i%2]);b.onclick=()=>select(i);$('#looks').append(b);
});
if(!boot){
 const reel=document.createElement('button');reel.dataset.id=-1;reel.textContent=t('Все','All');reel.style.setProperty('--sw','#fff');reel.onclick=()=>select(-1);$('#looks').prepend(reel);
}
select(boot?0:-1);rate(1);

$('#marks').textContent=boot?t('Снято с LCD Project X 　·　 6 цветов × 2 варианта фона','Project X LCD capture　 ·　 6 colours × 2 backgrounds'):t('Снято с LCD Project X　 ·　 8 вариантов оформления','Project X LCD capture　 ·　 8 layouts');
$('#no2').textContent=t('01　/　ДВИЖЕНИЕ','01　/　MOTION');
$('#compare').textContent=t('Сравнить переходы','Compare transitions');
$('#no3').textContent=t('02　/　ГАЛЕРЕЯ','02　/　GALLERY');
$('#stills').textContent=boot?t('Все 12 палитр','All 12 palettes'):t('Все 8 тем','All 8 layouts');
const gallery=[],dlg=$('dialog');
let index=0;
function view(n){
 index=(n+gallery.length)%gallery.length;
 const img=gallery[index];
 $('dialog img').src=img.src;$('dialog img').alt=img.alt;
 $('dialog span').textContent=img.alt+'　'+(index+1)+' / '+gallery.length;
 if(!dlg.open){film.pause();stop();dlg.showModal()}
}
slides.forEach(([file,label],i)=>{
 const b=document.createElement('button');
 b.innerHTML='<img src="media/'+file+'.png" alt="'+label+'"><span>'+label+' ↗</span>';
 gallery.push(b.firstChild);b.onclick=()=>view(i);$('.grid').append(b);
});
$('#prev').onclick=()=>view(index-1);$('#forward').onclick=()=>view(index+1);
document.onkeydown=e=>{if(dlg.open&&['ArrowRight','ArrowLeft'].includes(e.key))view(index+(e.key==='ArrowRight'?1:-1))};
$('#disclosure').textContent=t('Записано с активного буфера LCD на Project X. Видео показывает короткие фрагменты реальных переходов. Частота обновления экрана и число уникальных кадров могут отличаться. ','Captured from the active LCD buffer of a Project X. These short excerpts show real transitions. Display refresh and the number of unique frames can differ. ')+(boot?t('Список загрузки и экран настроек записаны отдельно.','The boot list and settings were captured separately.'):t('Названия тем приведены по меню OpenATM.','Theme names follow the OpenATM menu.'));
$('#next').href=all('nav a')[+!boot].href;
$('#next').textContent=(boot?'Launcher':'Multiboot')+'　→';
