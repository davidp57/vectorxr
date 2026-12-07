<script setup lang="ts">
import { computed } from 'vue'

import { t, type MessageKey } from '../i18n/index.ts'
import { defaultHeadSmoothingSettings, headSmoothingLimits, type HeadSmoothingNumberKey, type HeadSmoothingSettings } from '../lib/model'

// Shared Head Smoothing editor for the Default Profile and each custom
// profile. The One-Euro parameters sit in an advanced section: the defaults
// are the values validated in flight. Fields mutate the passed-in reactive
// `settings` object directly.
const props = defineProps<{
  settings: HeadSmoothingSettings
}>()

interface NumberField {
  key: HeadSmoothingNumberKey
  label: MessageKey
  help: MessageKey
  step: number
}

const rotationFields: NumberField[] = [
  { key: 'rotationMinCutoff', label: 'utilities.headSmoothing.fields.minCutoff.label', help: 'utilities.headSmoothing.fields.minCutoff.help', step: 0.05 },
  { key: 'rotationBeta', label: 'utilities.headSmoothing.fields.beta.label', help: 'utilities.headSmoothing.fields.rotationBeta.help', step: 0.1 },
  { key: 'rotationDCutoff', label: 'utilities.headSmoothing.fields.dCutoff.label', help: 'utilities.headSmoothing.fields.dCutoff.help', step: 0.1 },
]
const positionFields: NumberField[] = [
  { key: 'positionMinCutoff', label: 'utilities.headSmoothing.fields.minCutoff.label', help: 'utilities.headSmoothing.fields.minCutoff.help', step: 0.05 },
  { key: 'positionBeta', label: 'utilities.headSmoothing.fields.beta.label', help: 'utilities.headSmoothing.fields.positionBeta.help', step: 1 },
  { key: 'positionDCutoff', label: 'utilities.headSmoothing.fields.dCutoff.label', help: 'utilities.headSmoothing.fields.dCutoff.help', step: 0.1 },
]

// The values validated in flight, to come back to after an experiment.
const validated = defaultHeadSmoothingSettings()
const isValidated = computed(() =>
  (Object.keys(validated) as (keyof HeadSmoothingSettings)[]).every((key) => props.settings[key] === validated[key]),
)
function restoreValidated() {
  Object.assign(props.settings, defaultHeadSmoothingSettings())
}
</script>

<template>
  <div class="space-y-3">
    <p class="text-sm leading-6 text-muted">{{ t('utilities.headSmoothing.fields.summary') }}</p>

    <details class="section-disclosure rounded-[1rem] border p-4 surface-panel-soft" data-headsmoothing-advanced>
      <summary class="flex flex-wrap items-center gap-2">
        <svg aria-hidden="true" class="section-chevron h-3.5 w-3.5" viewBox="0 0 20 20" fill="currentColor">
          <path fill-rule="evenodd" d="M7.2 14.8a1 1 0 0 1 0-1.4L10.6 10 7.2 6.6a1 1 0 1 1 1.4-1.4l4.1 4.1a1 1 0 0 1 0 1.4l-4.1 4.1a1 1 0 0 1-1.4 0Z" clip-rule="evenodd" />
        </svg>
        <span class="eyebrow text-xs font-semibold uppercase tracking-[0.24em]">{{ t('utilities.headSmoothing.fields.advanced.heading') }}</span>
        <span class="text-xs text-muted">{{ isValidated ? t('utilities.headSmoothing.fields.advanced.validated') : t('utilities.headSmoothing.fields.advanced.custom') }}</span>
      </summary>

      <p class="mt-3 text-xs leading-5 text-muted">{{ t('utilities.headSmoothing.fields.advanced.help') }}</p>

      <div class="mt-3 grid gap-3 xl:grid-cols-2">
        <div class="space-y-3 rounded-[1rem] border p-4" style="border-color: var(--app-border)" data-headsmoothing-group="rotation">
          <p class="eyebrow text-xs uppercase tracking-[0.18em]">{{ t('utilities.headSmoothing.fields.rotation.heading') }}</p>
          <label v-for="field in rotationFields" :key="field.key" class="block text-sm font-medium">
            {{ t(field.label) }}
            <input v-model.number="settings[field.key]" class="app-input mt-2 w-full rounded-[0.75rem] px-3 py-2 text-sm" type="number" :min="headSmoothingLimits[field.key].min" :max="headSmoothingLimits[field.key].max" :step="field.step" />
            <span class="mt-1 block text-xs font-normal leading-5 text-muted">{{ t(field.help, { min: headSmoothingLimits[field.key].min, max: headSmoothingLimits[field.key].max }) }}</span>
          </label>
        </div>

        <div class="space-y-3 rounded-[1rem] border p-4" style="border-color: var(--app-border)" data-headsmoothing-group="position">
          <p class="eyebrow text-xs uppercase tracking-[0.18em]">{{ t('utilities.headSmoothing.fields.position.heading') }}</p>
          <div>
            <label class="pill-toggle inline-flex items-center gap-3 rounded-full px-4 py-2 text-sm font-medium">
              <input v-model="settings.smoothPosition" class="h-4 w-4 accent-depthxr-copper" type="checkbox" />
              {{ t('utilities.headSmoothing.fields.smoothPosition.label') }}
            </label>
            <p class="mt-1 text-xs leading-5 text-muted">{{ t('utilities.headSmoothing.fields.smoothPosition.help') }}</p>
          </div>
          <label v-for="field in positionFields" :key="field.key" class="block text-sm font-medium" :class="settings.smoothPosition ? '' : 'opacity-55'">
            {{ t(field.label) }}
            <input v-model.number="settings[field.key]" class="app-input mt-2 w-full rounded-[0.75rem] px-3 py-2 text-sm" type="number" :disabled="!settings.smoothPosition" :min="headSmoothingLimits[field.key].min" :max="headSmoothingLimits[field.key].max" :step="field.step" />
            <span class="mt-1 block text-xs font-normal leading-5 text-muted">{{ t(field.help, { min: headSmoothingLimits[field.key].min, max: headSmoothingLimits[field.key].max }) }}</span>
          </label>
        </div>
      </div>

      <button class="button-secondary mt-3 rounded-[0.75rem] px-3.5 py-2 text-sm font-semibold" type="button" :disabled="isValidated" data-headsmoothing-restore @click="restoreValidated">
        {{ t('utilities.headSmoothing.fields.advanced.restore') }}
      </button>
    </details>
  </div>
</template>
