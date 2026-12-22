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
const colors=boot?['#8ad6ff','#ffd796']:['#ffabce','#83e7d8','#8ad6ff','#79efbf','#ffc77c','#ff9dbe','#ffba7d','#e1e97a'];
const washes=boot?['#17334b','#573320']:['#472034','#123e40','#193a55','#173d30','#583c22','#50263b','#502b1e','#38421b'];
const slides=boot?['Glacier','Jade','Apricot','Guava','Yuzu','Titanium'].flatMap(x=>
 ['dark','light'].map((m,i)=>[x.toLowerCase()+'-'+m,x+' · '+t(i?'Светлая':'Тёмная',i?'Light':'Dark')])):
 [['00-orchid','Grid / Orchid'],['00-lagoon','Default / Lagoon'],['01-rail','PS5'],['02-tiles','Xbox Series X'],['03-wide','Switch 2'],['04-neon',t('Неоновый город','Neon city')],['05-cartridge',t('Картриджи','Cartridges')],['06-arcade','Raster Arcade']];
const names=boot?[t('Тёмная','Dark'),t('Светлая','Light')]:slides.map(s=>s[1]);
const media=i=>'media/'+slides[i][0];
const notes=boot?[
 t('Выбор системы и переход в настройки экрана. Проследите за светлой полосой выделения на тёмном фоне Glacier.','Follow the pale focus bar through the boot list and display settings in Glacier Dark.'),
 t('Светлая версия Glacier. Тот же маршрут помогает сравнить контраст текста и движение боковой панели.','The same route in Glacier Light makes it easy to compare text contrast and the sliding sidebar.')
]:[
 t('Розовая рамка переходит от плитки Mega Drive к обложкам. При выходе сетка платформ возвращается на экран.','Follow the pink selection from Mega Drive to its covers, then back to the platform grid.'),
 t('Консоль уступает место сетке обложек. При возврате обратите внимание на движение списка справа.','The console gives way to the cover grid. Watch the list slide back in on the right.'),
 t('Платформы выстроены в одну линию. При открытии списка игр панель с изображением консоли сдвигается в сторону.','The hardware sits on a single rail. The console panel slides aside when the game list opens.'),
 t('Шесть плиток на экране. Сравните, как выделяется платформа и как рамка переходит между обложками.','Six tiles share the screen. Compare the platform highlight with the selection moving across the covers.'),
 t('Крупные фотографии приставок сменяются компактной библиотекой. После возврата снова видна горизонтальная лента.','Large hardware photos give way to a compact library. The horizontal strip returns when the list closes.'),
 t('В центре экрана консоль, под ней лента платформ. При выборе игры справа появляется крупная обложка.','A console sits above the platform strip. Inside the library the selected cover appears on the right.'),
 t('Приставки показаны как картриджи. После просмотра обложек видно, как меняется наклон соседних картриджей.','Systems appear as cartridges. Watch the neighbouring cartridges tilt when the platform carousel returns.'),
 t('Крупные карточки движутся по дуге. Сравните карусель платформ с переходом между играми.','Large cards travel along an arc. Compare the carousel with the movement between games.')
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
  const percent=Number(seek.value);
  block.lastChild.onloadedmetadata=()=>{rate(speed);block.lastChild.currentTime=percent*block.lastChild.duration};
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
film.onclick=()=>{if(!film.controls)play.click()};
document.addEventListener('fullscreenchange',()=>{film.controls=document.fullscreenElement===film});
film.onplay=stop;film.onpause=labels;
play.onclick=()=>film.paused?film.play():film.pause();
function select(i){
 const at=film.currentTime || 0, running=!film.paused;

 document.documentElement.style.setProperty('--a',colors[i]);
 document.documentElement.style.setProperty('--wash',washes[i]);
 $('#intro').textContent=notes[i];
 film.poster=media(i)+'.png';
 film.src=$('#save').href=media(i)+'.mp4';
 film.currentTime=at;
 film.onloadedmetadata=()=>{rate(speed);updatePosition()};
 if(running)film.play();
 all('#looks button').forEach(b=>{
  const active=i===Number(b.dataset.id);
  b.classList.toggle('on',active);
  b.setAttribute('aria-pressed',String(active));
 });
 labels();
}
names.forEach((name,i)=>{
 const b=document.createElement('button');b.dataset.id=i;b.textContent=name.split(' / ').pop();
 b.style.setProperty('--sw',colors[i]);b.onclick=()=>select(i);$('#looks').append(b);
});
const pos=$('#position'), stamp=$('#stamp');
function timecode(n){return '0:'+String(Math.floor(n)).padStart(2,'0')}
function updatePosition(){
 if(!film.duration)return;
 pos.max=film.duration;
 pos.value=film.currentTime;
 stamp.textContent=timecode(film.currentTime)+' / '+timecode(film.duration);
}
pos.oninput=()=>{film.currentTime=+pos.value;updatePosition()};
film.ontimeupdate=updatePosition;
$('#expand').onclick=()=>{
 if(film.requestFullscreen)film.requestFullscreen();
 else if(film.webkitEnterFullscreen)film.webkitEnterFullscreen();
};
$('#expand').title=t('На весь экран','Full screen');
const jumps=boot?[[0,t('Системы','Systems')],[4.6,t('Прокрутка','Scroll')],[8.2,t('Экран','Display')],[11.1,t('Разделы','Categories')]]:
 [[1.25,t('Список игр','Game list')],[3.4,t('Обложки','Covers')],[11.3,t('Назад','Back')],[13.35,t('Платформы','Platforms')]];
for(const [sec,label] of jumps){
 const button=document.createElement('button');
 button.textContent=label;
 button.onclick=()=>{film.currentTime=sec;film.play()};
 $('#jumps').append(button);
}
select(0);rate(1);

$('#marks').textContent=boot?t('Снято с LCD Project X 　·　 6 цветов × 2 варианта фона','Project X LCD capture　 ·　 6 colours × 2 backgrounds'):t('Снято с LCD Project X　 ·　 8 тем по 16 секунд','Project X LCD capture　 ·　 8 layouts · 16 seconds each');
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
$('#disclosure').textContent=t('Записано с активного буфера LCD на Project X. Частота обновления экрана и число уникальных кадров могут отличаться. ','Captured from the active LCD buffer of a Project X. Display refresh and the number of unique frames can differ. ')+(boot?t('Список загрузки и настройки записаны отдельно. Между нажатиями оставлены паузы.','The boot list and settings were captured separately with pauses between inputs.'):t('Переходы записаны отдельно и смонтированы на общей шкале времени. При пропусках захвата и в паузах показан последний кадр.','Transitions were captured separately and edited on a shared timeline. Each pause or missed sample holds the last captured frame.'));
$('#next').href=all('nav a')[+!boot].href;
$('#next').textContent=(boot?'Launcher':'Multiboot')+'　→';
