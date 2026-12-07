import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'
import {
  createHeadSmoothingProfile,
  defaultConfig,
  defaultHeadSmoothingModule,
  defaultHeadSmoothingSettings,
  headSmoothingLimits,
  headSmoothingNumberKeys,
  normalizeConfig,
  normalizeHeadSmoothingSettings,
  savedBindingConflictWarnings,
} from '../src/lib/model.ts'
import { validateConfig } from '../src/lib/validation.ts'

const schema = JSON.parse(readFileSync(new URL('../../config/vectorxr.schema.json', import.meta.url), 'utf8'))
const dcs = { id: 'dcs', name: 'DCS', enabled: true, match: { exe: 'DCS.exe' } }
const keyboard = (...chord) => ({ type: 'keyboard', chord })
// The values validated in flight in DCS with the AH-64D (the layer's defaults).
const validated = {
  rotationMinCutoff: 1,
  rotationBeta: 2,
  rotationDCutoff: 1,
  smoothPosition: true,
  positionMinCutoff: 0.5,
  positionBeta: 20,
  positionDCutoff: 1,
}

test('configs written before Head Smoothing load with it off and the validated values', () => {
  const config = defaultConfig()
  delete config.modules.headsmoothing
  const normalized = normalizeConfig(config)
  assert.deepEqual(normalized.modules.headsmoothing, defaultHeadSmoothingModule())
  assert.deepEqual(JSON.parse(JSON.stringify(normalized.modules.headsmoothing)), { enabled: false, toggleBindings: [], defaults: validated, profiles: [] })
  assert.deepEqual(validateConfig(normalized), [])
  // Defaults are fresh objects, never shared between calls.
  defaultHeadSmoothingSettings().rotationBeta = 9
  defaultHeadSmoothingModule().toggleBindings.push(keyboard('F9'))
  assert.deepEqual(defaultHeadSmoothingSettings(), validated)
  assert.deepEqual(defaultConfig().modules.headsmoothing.toggleBindings, [])
})

test('the headsmoothing block round-trips through normalization unchanged', () => {
  const config = defaultConfig()
  config.applications.push(dcs)
  config.modules.headsmoothing = {
    enabled: true,
    toggleBindings: [keyboard('Ctrl', 'Alt', 'F9')],
    defaults: { ...validated, rotationBeta: 3.5 },
    profiles: [{ name: 'DCS', enabled: true, applicationIds: ['dcs'], settings: { ...validated, smoothPosition: false, positionBeta: 40 } }],
  }
  const normalized = normalizeConfig(JSON.parse(JSON.stringify(config)))
  assert.deepEqual(normalized.modules.headsmoothing, config.modules.headsmoothing)
})

test('out-of-range or missing numbers are clamped or fall back, never rejected', () => {
  const settings = normalizeHeadSmoothingSettings({ rotationMinCutoff: 0, rotationBeta: 500, positionDCutoff: 'x', smoothPosition: 'yes' })
  assert.equal(settings.rotationMinCutoff, headSmoothingLimits.rotationMinCutoff.min)
  assert.equal(settings.rotationBeta, headSmoothingLimits.rotationBeta.max)
  assert.equal(settings.positionDCutoff, validated.positionDCutoff)
  assert.equal(settings.smoothPosition, true)
  // Fine values are kept as written: no rounding.
  assert.equal(normalizeHeadSmoothingSettings({ rotationMinCutoff: 0.65 }).rotationMinCutoff, 0.65)
})

test('a new profile copies the Default Profile settings', () => {
  const defaults = { ...validated, rotationBeta: 4 }
  const profile = createHeadSmoothingProfile(defaults, ['dcs'])
  assert.deepEqual(profile.settings, defaults)
  assert.notEqual(profile.settings, defaults)
  assert.deepEqual(profile.applicationIds, ['dcs'])
  assert.equal(profile.enabled, true)
})

test('the schema describes what the app writes, with the layer limits and defaults', () => {
  const module = schema.$defs.headSmoothingModule
  assert.equal(schema.$defs.modules.properties.headsmoothing.$ref, '#/$defs/headSmoothingModule')
  assert.ok(!schema.$defs.modules.required.includes('headsmoothing'))
  for (const key of Object.keys(defaultHeadSmoothingModule())) assert.ok(key in module.properties, key)
  assert.equal(module.properties.enabled.default, false)

  const settings = schema.$defs.headSmoothingSettings.properties
  assert.deepEqual(Object.keys(settings).sort(), Object.keys(validated).sort())
  for (const [key, value] of Object.entries(validated)) assert.equal(settings[key].default, value, key)
  for (const key of headSmoothingNumberKeys) {
    assert.deepEqual([settings[key].minimum, settings[key].maximum], [headSmoothingLimits[key].min, headSmoothingLimits[key].max], key)
  }
  for (const key of Object.keys(createHeadSmoothingProfile(validated))) {
    assert.ok(key in schema.$defs.headSmoothingProfile.properties, key)
  }
})

test('the toggle binding takes part in binding conflict warnings', () => {
  const config = defaultConfig()
  config.modules.headsmoothing.toggleBindings = [keyboard('Ctrl', 'Alt', 'F9')]
  config.modules.mirror.bindings = [keyboard('Ctrl', 'Alt', 'F9')]
  assert.ok(savedBindingConflictWarnings(config, config.modules.headsmoothing.toggleBindings).length > 0)
})
