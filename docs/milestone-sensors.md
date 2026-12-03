# Sensor views: infrared first

The plan's sensor views (`fovea-plan.md`, "Sensor views (future)"), from milestone 14's later list, started with a long-wave infrared camera: a View like a display channel with its own render mode, showing what such a camera does with generic, publicly documented behaviour.

Each step is its own pull request.

## Steps

1. **An infrared view** (D-061). `mode = "infrared"` on a channel: the scene's temperatures from a simple thermal model (the air's daily swing, each surface class's held heat and the sun on it now, a cold clear sky, the path through the air), classes taken from the photographs; the sensor's blur, noise, gain and level, white or black hot. Done.
2. **Pointed and set by the host.** CIGI 3.3's View Control (the view's pointing), View Definition (its field of view) and Sensor Control (on, polarity, gain and level), from the ICD, as the rest of Fovea's CIGI; the air's temperature from Atmosphere Control.
3. **Materials.** The database's materials layer (foundational decision 2) from land cover (USGS NLCD, the plan's source), roads and buildings, in place of the photographs' colours; models' material tags.
4. **A sourced model** (D-062). A surface energy balance for each class, its properties and formulas each read and cited, checked against a measured prairie day and a measured asphalt day. Done; left: a deep boundary, water, the sky by elevation, clouds.
5. **What else shows.** The sun's disc, hot lights, particle volumes (dust is partly transparent to long-wave infrared), and the weather bands.
