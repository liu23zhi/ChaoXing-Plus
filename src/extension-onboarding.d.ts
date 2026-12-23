export const ONBOARDING_KIND: string;
export const ONBOARDING_KEY: string;
export const ONBOARDING_COMPLETE: string;
export function isExtensionOnboardingTarget(value?: string): boolean;
export function isExtensionOnboardingSender(sender: unknown, extensionId: string): boolean;
export function registerOnboardingActions(chrome: unknown): boolean;
