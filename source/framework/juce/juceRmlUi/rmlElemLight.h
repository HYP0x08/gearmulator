#pragma once

#include "rmlElement.h"

#include "RmlUi/Core/CallbackTexture.h"
#include "RmlUi/Core/Geometry.h"

#include <memory>

namespace juceRmlUi
{
	// <light>: the LEDs and the display backlight of a hardware panel. They are dimmed by PWM as on the real thing, the
	// eye sees that as a slow beat and a little jitter.
	//
	// By default it is one LED of the size of the element, in the colour of the "color" property. It is lit while the
	// next button above it is checked, or always with the attribute on="1". Its opacity dims the light, not the lens.
	//
	// In a knob it is the row of LEDs around the cap that shows the value. The attribute from="center" lights them from
	// the middle, for a bipolar parameter.
	//
	// type="backlight" darkens whatever is below the element in step with the PWM of a display backlight.
	class ElemLight : public Element
	{
	public:
		explicit ElemLight(Rml::CoreInstance& _coreInstance, const Rml::String& _tag);

		// a steady light needs no redraw, which saves battery on a mobile device
		static void setFlickerEnabled(bool _enabled);
		static bool isFlickerEnabled();

	private:
		enum class Pwm { Led, Backlight };

		void OnRender() override;
		void OnPropertyChange(const Rml::PropertyIdSet& _changedProperties) override;

		float getPwm(Pwm _pwm, uint32_t _index) const;

		void addLed(Rml::Mesh& _mesh, Rml::Vector2f _center, float _radius, bool _on, float _pwm) const;

		void renderLed();
		void renderKnobLeds(float _percent);
		void renderBacklight();
		void render(Rml::Mesh&& _mesh, bool _textured);

		void createTexture();

		std::shared_ptr<Rml::CallbackTexture> m_texture;	// all lights of a colour share one
		Rml::Geometry m_geometry;
		const uint32_t m_index;
	};
}
