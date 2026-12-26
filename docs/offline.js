// SPDX-License-Identifier: Apache-2.0
// Keep a copy of the page, so that it opens without internet, for example
// from the home screen of a phone. A newer page replaces it when online.
const CACHE='timbre', PAGES=['./','manifest.webmanifest','icon-180.png','icon-512.png'];
addEventListener('install',e=>e.waitUntil(caches.open(CACHE)
  .then(c=>c.addAll(PAGES.map(p=>new Request(p,{cache:'reload'})))).then(()=>skipWaiting())));
addEventListener('activate',e=>e.waitUntil(clients.claim()));
async function answer(request) {
  const cache=await caches.open(CACHE), saved=await cache.match(request,{ignoreSearch:true});
  const online=fetch(request,{cache:'no-cache'}).then(async r=>{
    if(r.ok) await cache.put(request,r.clone());
    return r;
  });
  if(!saved) return online;
  // A weak connection must not keep the page from opening.
  return Promise.race([online.then(r=>r.ok?r:saved).catch(()=>saved),new Promise(r=>setTimeout(r,3000,saved))]);
}
addEventListener('fetch',e=>{
  if(e.request.method==='GET' && new URL(e.request.url).origin===location.origin) e.respondWith(answer(e.request));
});
