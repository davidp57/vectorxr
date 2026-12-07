<script setup lang="ts">
import { computed } from 'vue'

import BindingConflictWarnings from './BindingConflictWarnings.vue'
import BindingListEditor from './BindingListEditor.vue'
import DefaultProfileExclusions from './DefaultProfileExclusions.vue'
import HeadSmoothingSettingsFields from './HeadSmoothingSettingsFields.vue'
import I18nText from './I18nText.vue'
import ProfileShell from './ProfileShell.vue'
import SetupGuide from './SetupGuide.vue'
import { t, type MessageKey } from '../i18n/index.ts'
import { savedBindingConflictWarnings, type HeadSmoothingSettings, type RegisteredApplication, type VectorXRConfig } from '../lib/model'

// Head Smoothing: a One-Euro filter on the head pose, set per game like an
// enhancement, with a Default Profile (off) and custom profiles.
const props = defineProps<{
  config: VectorXRConfig
  applications: RegisteredApplication[]
}>()

defineEmits<{
  addHeadSmoothingProfile: []
  removeHeadSmoothingProfile: [index: number]
  syncHeadSmoothingProfileName: [index: number]
}>()

const headSmoothing = computed(() => props.config.modules.headsmoothing)
const warnings = computed(() => savedBindingConflictWarnings(props.config, headSmoothing.value.toggleBindings))
const notes: Array<{ label: MessageKey; body: MessageKey }> = [
  { label: 'utilities.headSmoothing.notes.what.label', body: 'utilities.headSmoothing.notes.what.body' },
  { label: 'utilities.headSmoothing.notes.world.label', body: 'utilities.headSmoothing.notes.world.body' },
  { label: 'utilities.headSmoothing.notes.together.label', body: 'utilities.headSmoothing.notes.together.body' },
  { label: 'utilities.headSmoothing.notes.separateLayer.label', body: 'utilities.headSmoothing.notes.separateLayer.body' },
]

const profileWarnings = computed(() => {
  const found = new Map<number, string[]>()
  const firstProfileByApplication = new Map<string, number>()
  const applicationNameById = new Map(props.applications.map((application) => [application.id, application.name]))

  headSmoothing.value.profiles.forEach((profile, index) => {
    if (!profile.enabled) {
      return
    }

    for (const applicationId of profile.applicationIds) {
      const firstIndex = firstProfileByApplication.get(applicationId)
      if (firstIndex === undefined) {
        firstProfileByApplication.set(applicationId, index)
        continue
      }

      const appName = applicationNameById.get(applicationId) ?? applicationId
      found.set(index, [
        ...(found.get(index) ?? []),
        t('utilities.headSmoothing.customProfiles.duplicateApplication', { application: appName, profile: firstIndex + 1 }),
      ])
    }
  })

  return found
})

function settingsSummary(settings: HeadSmoothingSettings) {
  return t('utilities.headSmoothing.summary', { value: settings.rotationMinCutoff })
}
</script>

<template>
  <article class="rounded-[1.25rem] border p-5 shadow-panel backdrop-blur surface-panel" data-utility="headsmoothing">
    <div class="mb-4">
      <h2 class="text-2xl font-semibold tracking-tight">{{ t('utilities.headSmoothing.heading') }}</h2>
      <p class="mt-2 max-w-3xl text-sm leading-6 text-muted">{{ t('utilities.headSmoothing.intro') }}</p>
      <p class="mt-1 max-w-3xl text-xs leading-5 text-muted" role="note">{{ t('utilities.headSmoothing.liveNote') }}</p>
    </div>

    <SetupGuide class="mb-3" :title="t('utilities.headSmoothing.notes.title')" :summary="t('utilities.headSmoothing.notes.summary')">
      <ul class="list-disc space-y-1 pl-5 text-sm leading-6">
        <I18nText v-for="note in notes" :key="note.body" :keypath="note.body" tag="li">
          <template #label><strong>{{ t(note.label) }}</strong></template>
        </I18nText>
      </ul>
    </SetupGuide>

    <div class="mb-4 space-y-4">
      <BindingConflictWarnings :warnings="warnings" />

      <BindingListEditor
        v-model="headSmoothing.toggleBindings"
        :label="t('utilities.headSmoothing.binding.label')"
        :description="t('utilities.headSmoothing.binding.description')"
        :none-text="t('utilities.headSmoothing.binding.none')"
      />
    </div>

    <details class="section-disclosure border-t pt-4" style="border-color: var(--app-border)" open>
      <summary class="flex flex-wrap items-center gap-2">
        <svg aria-hidden="true" class="section-chevron h-3.5 w-3.5" viewBox="0 0 20 20" fill="currentColor">
          <path fill-rule="evenodd" d="M7.2 14.8a1 1 0 0 1 0-1.4L10.6 10 7.2 6.6a1 1 0 1 1 1.4-1.4l4.1 4.1a1 1 0 0 1 0 1.4l-4.1 4.1a1 1 0 0 1-1.4 0Z" clip-rule="evenodd" />
        </svg>
        <span class="eyebrow text-xs font-semibold uppercase tracking-[0.24em]">{{ t('utilities.headSmoothing.defaultProfile.heading') }}</span>
        <span class="text-xs text-muted">{{ t('utilities.headSmoothing.defaultProfile.appliesTo') }}</span>
        <span v-if="headSmoothing.enabled" class="ml-auto rounded-full px-2.5 py-1 text-xs font-semibold uppercase tracking-[0.14em] chip-accent">
          {{ settingsSummary(headSmoothing.defaults) }}
        </span>
      </summary>
      <div class="mt-3 flex flex-wrap items-center gap-2">
        <label class="pill-toggle inline-flex items-center gap-3 rounded-full px-4 py-2 text-sm font-medium">
          <input v-model="headSmoothing.enabled" class="h-4 w-4 accent-depthxr-copper" type="checkbox" />
          {{ headSmoothing.enabled ? t('utilities.headSmoothing.defaultProfile.toggleOn') : t('utilities.headSmoothing.defaultProfile.toggleOff') }}
        </label>
        <DefaultProfileExclusions :applications="applications" :profiles="headSmoothing.profiles" />
      </div>
      <p v-if="!headSmoothing.enabled" class="mt-2 text-xs text-muted">
        {{ t('utilities.headSmoothing.defaultProfile.offNote') }}
      </p>
      <HeadSmoothingSettingsFields v-else class="mt-3" :settings="headSmoothing.defaults" />
    </details>
  </article>

  <section class="mt-4 space-y-3" data-utility="headsmoothing-profiles">
    <div class="sticky top-0 z-20 flex flex-wrap items-center justify-between gap-3 rounded-[1rem] border px-4 py-3 shadow-panel backdrop-blur surface-panel-strong">
      <div class="min-w-0 flex-1">
        <h2 class="text-lg font-semibold tracking-tight">{{ t('utilities.headSmoothing.customProfiles.heading') }}</h2>
        <p class="text-sm text-muted">{{ t('utilities.headSmoothing.customProfiles.description') }}</p>
      </div>
      <button
        class="button-accent rounded-[0.75rem] px-5 py-2.5 text-sm font-medium"
        type="button"
        @click="$emit('addHeadSmoothingProfile')"
      >
        {{ t('utilities.headSmoothing.customProfiles.add') }}
      </button>
    </div>

    <ProfileShell
      v-for="(profile, index) in headSmoothing.profiles"
      :key="`headsmoothing-profile-${index}`"
      :index="index"
      :profile="profile"
      :applications="applications"
      :module-label="t('utilities.headSmoothing.heading')"
      :warnings="profileWarnings.get(index)"
      @remove="$emit('removeHeadSmoothingProfile', index)"
      @sync-name="$emit('syncHeadSmoothingProfileName', index)"
    >
      <template #badges>
        <span v-if="profile.enabled" class="rounded-full px-3 py-1 text-xs font-semibold uppercase tracking-[0.16em] chip-accent">{{ settingsSummary(profile.settings) }}</span>
      </template>

      <HeadSmoothingSettingsFields :settings="profile.settings" />
    </ProfileShell>

    <div
      v-if="headSmoothing.profiles.length === 0"
      class="rounded-[1rem] border border-dashed px-6 py-7 text-center text-sm surface-panel-soft"
    >
      {{ t('utilities.headSmoothing.customProfiles.empty') }}
    </div>
  </section>
</template>
