<template>
  <footer v-if="$nav.currentPage > 1"
          class="absolute bottom-3 left-14 right-14 flex justify-between text-sm opacity-40">
    <span>github.com/parttimenerd/native-java-agent-hacks</span>
    <span>{{ $nav.currentPage }} / {{ $nav.total }}</span>
  </footer>
</template>
